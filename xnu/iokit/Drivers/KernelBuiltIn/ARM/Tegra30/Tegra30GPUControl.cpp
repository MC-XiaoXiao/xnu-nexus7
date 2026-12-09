/* SPDX-License-Identifier: BSD-2-Clause
 * Independently implemented cold handoff, using register facts from Linux
 * v6.1 Tegra30 clk/PMC/MC/SMMU/Host1x and U-Boot Tegra30 clock tables.
 * Does not copy Linux driver implementation or reset the display/Host1x.
 */
#include "Tegra30GPUControl.h"
#include "Tegra30Host1x.h"
#include <string.h>
namespace TegraGPU {
namespace {
const uint32_t groups[]={0x240,0x244,0x248,0x24c,0x264,0x280,0x238,0x23c,
                         0x268,0x26c,0x254,0x250,0x270,0x278,0x27c,0x258};
enum { GPU0=1U<<24,GPU1=1U<<2,HostClock=1U<<28,
       Power0=1U<<1,Power1=1U<<13,ChannelBase=Channel*0x4000,
       FIFOSetup=0x3080+Channel*4,FIFOBase=448,FIFOLimit=511 };
bool pllp408(uint32_t osc,uint32_t pll) {
    if((pll&0xc8000000U)!=0x48000000U)return false; // enabled, locked, not bypassed
    if(!(pll&(1U<<28)))return true; // Tegra30's fixed PLLP mode is 408 MHz
    const uint32_t hz[16]={13000000,16800000,0,0,19200000,38400000,0,0,
                           12000000,48000000,0,0,26000000,0,0,0};
    uint32_t reference=hz[osc>>28],refdiv=(osc>>26)&3;
    uint32_t m=pll&31,n=(pll>>8)&1023,p=(pll>>20)&7;
    if(!reference || refdiv==3 || !m || !n)return false;
    return (uint64_t)(reference>>refdiv)*n==408000000ULL*(m<<p);
}
}
Control::Control():held(false),modified(false),ready(false),clockSource(0x80000006U),clockRate(102000000U){memset(&io,0,sizeof(io));}
bool Control::channelsIdle() const {
    for(uint32_t i=0;i<8;++i) {
        uint32_t base=i*0x4000;
        if(!(io.read(io.context,Host1x,base+TegraHost1x::FIFOStatus)&TegraHost1x::FIFOEmpty))return false;
        uint32_t put=io.read(io.context,Host1x,base+TegraHost1x::DMAPut);
        uint32_t get=io.read(io.context,Host1x,base+TegraHost1x::DMAGet);
        bool stopped=(io.read(io.context,Host1x,base+TegraHost1x::DMAControl)&TegraHost1x::Stop)!=0;
        // On the board's cold U-Boot handoff every channel is stopped with
        // PUT=0 and an empty FIFO, but START/GET/END have unspecified values.
        // GET only becomes meaningful after DMAINITGET. The provider still
        // requires exclusive ownership and both GPU partitions off/reset.
        // Once a nonzero PUT was published, require the original drain proof.
        if(put!=get && (!stopped || put))return false;
        // A reset, never-started channel may have DMASTOP=0 and all pointers
        // zero. Otherwise the loader must explicitly have stopped its fetcher.
        if(!stopped &&
           (io.read(io.context,Host1x,base+TegraHost1x::DMAStart) ||
            io.read(io.context,Host1x,base+TegraHost1x::DMAPut)))return false;
    }
    return true;
}
bool Control::groupsAvailable() const {
    for(unsigned i=0;i<sizeof(groups)/sizeof(groups[0]);++i) {
        uint32_t value=io.read(io.context,MC,groups[i]);
        if(!(value&0x80000000U))continue;
        if(groups[i]==0x250 || groups[i]==0x268 || groups[i]==0x26c ||
           (value&127)==HostASID || (value&127)==GraphicsASID)return false;
        // Enabling a previously disabled global SMMU must not activate a stale
        // foreign group. Already enabled foreign groups on other ASIDs survive.
        if(!(io.read(io.context,MC,0x10)&1))return false;
    }
    return true;
}
bool Control::preflight() const {
    if(!(io.read(io.context,CAR,0x10)&HostClock) || (io.read(io.context,CAR,4)&HostClock) ||
       !pllp408(io.read(io.context,CAR,0x50),io.read(io.context,CAR,0xa0)) ||
       !channelsIdle() || !groupsAvailable())return false;
    uint32_t power=io.read(io.context,PMC,0x38);
    // Empty Host1x FIFOs alone cannot prove GR3D has finished dispatched work.
    // Require each firmware GPU partition powered off or already held reset.
    if(((power&Power0) && !(io.read(io.context,CAR,4)&GPU0)) ||
       ((power&Power1) && !(io.read(io.context,CAR,0x358)&GPU1)))return false;
    if(io.read(io.context,MC,0x200)&((1U<<6)|(1U<<12)|(1U<<13)))return false;
    for(uint32_t i=0;i<8;++i)if(i!=Channel) {
        uint32_t config=io.read(io.context,Host1x,0x3080+i*4);
        uint32_t base=config&511,limit=(config>>16)&511;
        if(base>limit || (base<=FIFOLimit && limit>=FIFOBase))return false;
    }
    if(io.read(io.context,MC,0x10)&1) {
        if(!(io.read(io.context,MC,0x18)&(1U<<29)) ||
           (io.read(io.context,MC,0x14)&31)!=16)return false;
    }
    return true;
}
bool Control::set(Block b,uint32_t offset,uint32_t mask,uint32_t value) {
    modified=true;
    io.write(io.context,b,offset,(io.read(io.context,b,offset)&~mask)|value);
    io.barrier(io.context);
    return (io.read(io.context,b,offset)&mask)==value;
}
bool Control::powerOn(uint32_t id) {
    for(unsigned retry=0;retry<100;++retry) {
        if(io.read(io.context,PMC,0x38)&(1U<<id))return true;
        modified=true;io.write(io.context,PMC,0x30,(1U<<8)|id);io.barrier(io.context);
        // Tegra30 uses the Tegra20 PMC toggle protocol: contention may drop a
        // command. Poll for ten microseconds before retrying that power-on.
        for(unsigned us=0;us<10;++us) {
            io.delayUS(io.context,1);
            if(io.read(io.context,PMC,0x38)&(1U<<id))return true;
        }
    }
    return false;
}
bool Control::initialize(const Operations &ops,uint32_t qualifiedClockHz) {
    if(qualifiedClockHz!=102000000U && qualifiedClockHz!=204000000U && qualifiedClockHz!=408000000U)return false;
    if(held || !ops.read || !ops.write || !ops.barrier || !ops.delayUS || !ops.reserve || !ops.release)return false;
    clockRate=qualifiedClockHz;clockSource=0x80000000U|(816000000U/clockRate-2U);
    io=ops;if(!io.reserve(io.context))return false;held=true;
    if(!preflight()){io.release(io.context);held=false;return false;}
    // No writes above this point. After the first write retain ownership even
    // on timeout/readback failure; never infer successful rollback from failure.
    if(!set(Host1x,ChannelBase+TegraHost1x::DMAControl,0xffffffffU,TegraHost1x::Stop) ||
       !set(Host1x,0x30ac,1U<<Channel,1U<<Channel) ||
       !set(Host1x,FIFOSetup,0x01ff01ffU,(FIFOLimit<<16)|FIFOBase))return false;
    io.write(io.context,CAR,0x300,GPU0);io.write(io.context,CAR,0x430,GPU1);io.barrier(io.context);modified=true;
    if(!(io.read(io.context,CAR,4)&GPU0) || !(io.read(io.context,CAR,0x358)&GPU1))return false;
    io.delayUS(io.context,10);
    // PLLP with an exact U7.1 divider, source mux2. A higher leaf rate requires
    // the provider's board/voltage qualification. Shared PLLs stay untouched.
    if(!set(CAR,0x158,0xc00000ffU,clockSource) ||
       !set(CAR,0x3b0,0xc00000ffU,clockSource) || !powerOn(1) || !powerOn(13))return false;
    io.delayUS(io.context,10);
    io.write(io.context,CAR,0x320,GPU0);io.write(io.context,CAR,0x440,GPU1);io.barrier(io.context);
    if(!(io.read(io.context,CAR,0x10)&GPU0) || !(io.read(io.context,CAR,0x360)&GPU1))return false;
    io.delayUS(io.context,10);
    io.write(io.context,PMC,0x34,Power0|Power1);io.barrier(io.context);io.delayUS(io.context,10);
    io.write(io.context,CAR,0x304,GPU0);io.write(io.context,CAR,0x434,GPU1);io.barrier(io.context);io.delayUS(io.context,10);
    if((io.read(io.context,CAR,4)&GPU0) || (io.read(io.context,CAR,0x358)&GPU1))return false;
    // Powered, clocked, reset GPU and idle Host1x have no new work. Flush any
    // inherited MC requests before changing translations. Do not flush gated
    // partitions or touch the independently scanning DC client bits.
    const uint32_t consumers=(1U<<6)|(1U<<12)|(1U<<13);
    if(!set(MC,0x200,consumers,consumers))return false;
    unsigned stable=0;
    for(unsigned attempt=0;attempt<1000 && stable<3;++attempt) {
        stable=(io.read(io.context,MC,0x204)&consumers)==consumers?stable+1:0;
        io.delayUS(io.context,10);
    }
    if(stable!=3 || !set(MC,0x200,consumers,0))return false;
    if(!(io.read(io.context,MC,0x10)&1)) {
        if(!set(MC,0x18,0xffffffffU,0x2000003fU) || !set(MC,0x14,0xffffffffU,0x20000010U))return false;
        io.write(io.context,MC,0x34,0);io.barrier(io.context);
        io.write(io.context,MC,0x30,0);io.barrier(io.context);
        if(!set(MC,0x10,1,1))return false;
        io.read(io.context,MC,0x1c); // drain posted MC writes
    }
    if(!set(AHB,0xe0,1U<<17,1U<<17))return false;
    // Disable only the polling-owned syncpoint's interrupts and clear its old
    // CPU0 status. Do not reset any counter, especially DC's syncpoint26.
    io.write(io.context,Host1x,0x3060,1U<<Syncpoint);
    io.write(io.context,Host1x,0x3040,1U<<Syncpoint);io.barrier(io.context);
    if(!set(Host1x,0x30ac,1U<<Channel,0))return false;
    ready=true;
    if(!owns(Tegra30DMA::Host1xHC,HostASID)){ready=false;return false;}
    return true;
}
bool Control::owns(Tegra30DMA::Domain kind,uint32_t asid) const {
    if(!held || !ready || (unsigned)kind>=Tegra30DMA::DomainCount ||
       asid!=(kind==Tegra30DMA::Host1xHC?HostASID:GraphicsASID))return false;
    if((io.read(io.context,PMC,0x38)&(Power0|Power1))!=(Power0|Power1) ||
       (io.read(io.context,CAR,0x10)&(GPU0|HostClock))!=(GPU0|HostClock) ||
       !(io.read(io.context,CAR,0x360)&GPU1) || (io.read(io.context,CAR,4)&(GPU0|HostClock)) ||
       (io.read(io.context,CAR,0x358)&GPU1) || !(io.read(io.context,MC,0x10)&1) ||
       !(io.read(io.context,AHB,0xe0)&(1U<<17)) || !channelsIdle() ||
       !pllp408(io.read(io.context,CAR,0x50),io.read(io.context,CAR,0xa0)) ||
       (io.read(io.context,CAR,0x158)&0xc00000ffU)!=clockSource ||
       (io.read(io.context,CAR,0x3b0)&0xc00000ffU)!=clockSource ||
       !(io.read(io.context,MC,0x18)&(1U<<29)) ||
       (io.read(io.context,MC,0x14)&31)!=16 ||
       (io.read(io.context,MC,0x200)&((1U<<6)|(1U<<12)|(1U<<13))) ||
       (io.read(io.context,Host1x,FIFOSetup)&0x01ff01ffU)!=((FIFOLimit<<16)|FIFOBase) ||
       (io.read(io.context,Host1x,0x30ac)&(1U<<Channel)))return false;
    // Our groups can still be disabled during installation. Enabled groups
    // must use their reserved ASID, and no foreign group may acquire either.
    for(unsigned i=0;i<sizeof(groups)/sizeof(groups[0]);++i) {
        uint32_t value=io.read(io.context,MC,groups[i]);
        if(!(value&0x80000000U))continue;
        if(groups[i]==0x250) { if((value&127)!=HostASID)return false; }
        else if(groups[i]==0x268 || groups[i]==0x26c) { if((value&127)!=GraphicsASID)return false; }
        else if((value&127)==HostASID || (value&127)==GraphicsASID)return false;
    }
    return (io.read(io.context,Host1x,ChannelBase+TegraHost1x::DMAControl)&TegraHost1x::Stop)!=0;
}
}
