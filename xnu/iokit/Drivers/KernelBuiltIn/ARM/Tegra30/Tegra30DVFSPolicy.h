/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef TEGRA30_DVFS_POLICY_H
#define TEGRA30_DVFS_POLICY_H
#include "Nexus7PMIC.h"
#include "Tegra30LCDClock.h"
namespace TegraDVFS {
struct OPP {unsigned hz,uv;};
// Conservative subset of the worst NVIDIA CPU-G bin, including its 50MHz
// cold allowance. Core/EMC voltages and peripheral PLLs are never lowered.
static const OPP points[]={{300000000,950000},{408000000,950000},
    {600000000,975000},{800000000,1000000},{1000000000,1050000}};
enum {Count=sizeof(points)/sizeof(points[0])};
struct State {
    unsigned hz,uv;bool fault,suspended;
    State():hz(0),uv(0),fault(false),suspended(false) {}
};
inline unsigned coreFloor(unsigned cpu) {return cpu<900000?1000000:cpu<1000000?1100000:1200000;}
inline bool pllParameters(unsigned reference,unsigned rate,unsigned &m,unsigned &n) {
    if(!reference || rate<300000000 || rate>1000000000)return false;
    m=n=0;
    // NVIDIA tegra3_clocks.c uses these PLLX table entries at 1 GHz.
    // Equal output frequencies with a different M/N pair are not a reason
    // to replace its analog loop configuration with a generic ratio search.
    if(rate==1000000000) {
        switch(reference) {
        case 12000000:m=12;n=1000;break;
        case 13000000:m=13;n=1000;break;
        case 16800000:m=14;n=833;break;
        case 19200000:m=12;n=625;break;
        case 26000000:m=26;n=1000;break;
        default:return false;
        }
    } else {
        // The same driver's out-of-table policy uses 1/1.2 MHz comparison
        // clocks below 1 GHz. All selected OPPs exceed 200*cfreq, so P=1.
        unsigned comparison=0;
        switch(reference) {
        case 12000000:case 13000000:case 26000000:comparison=1000000;break;
        case 16800000:case 19200000:comparison=1200000;break;
        default:return false;
        }
        m=reference/comparison;n=rate/comparison;
    }
    const uint64_t actual=uint64_t(reference)*n/m;
    return m<=31 && n && n<=1023 && actual<=rate &&
        (rate-actual)*1000<=rate; // never exceed the operating point
}
template<class IO> bool setClock(IO &io,unsigned hz,unsigned &actual) {
    uint32_t policy=io.carRead(0x368),state=policy>>28;
    if((state!=1 && state!=2) || (io.flowRead(0x2c)&1))return false;
    unsigned reference=TegraLCD::oscillator(io.carRead(0x50));
    unsigned div=(io.carRead(0x50)>>26)&3;
    if(div>=3)return false;reference>>=div;
    unsigned m=0,n=0;if(!pllParameters(reference,hz,m,n))return false;
    // Change both RUN and IDLE sources to OSC before touching PLLX. A CPU
    // entering WFI during the transition must not select a disabled PLL.
    uint32_t safe=policy&~0xffU;
    io.carWrite(0x368,safe);io.delayUS(2);
    if((io.carRead(0x368)&0xff)!=0)return false;
    uint32_t old=io.carRead(0xe0),misc=io.carRead(0xe4);
    io.carWrite(0xe0,old&~(1U<<30));
    uint32_t value=(old&~((1U<<31)|(1U<<30)|(7U<<20)|(1023U<<8)|31U))|(n<<8)|m;
    misc=(misc&~((15U<<8)|(1U<<20)))|(8U<<8)|(1U<<18);
    if(hz>=850000000)misc|=1U<<20;
    io.carWrite(0xe4,misc);io.carWrite(0xe0,value|(1U<<30));
    bool locked=false;
    for(unsigned wait=0;wait<1000;++wait) {
        if(io.carRead(0xe0)&(1U<<27)) {locked=true;break;}
        io.delayUS(1);
    }
    if(!locked) {actual=TegraLCD::oscillator(io.carRead(0x50));return false;}
    // Tegra3 clock.h requires PLL_POST_LOCK_DELAY=50 before switching back.
    // Lock detection alone does not establish the analog settling margin.
    io.delayUS(50);
    const uint32_t baseMask=(1U<<31)|(1U<<30)|(7U<<20)|(1023U<<8)|31U,
        miscMask=(15U<<8)|(1U<<20)|(1U<<18);
    if((io.carRead(0xe0)&baseMask)!=((value|(1U<<30))&baseMask) ||
       (io.carRead(0xe4)&miscMask)!=(misc&miscMask)) {
        actual=TegraLCD::oscillator(io.carRead(0x50));return false;
    }
    io.carWrite(0x368,(safe&~0xffU)|0x88U);io.delayUS(2);
    if((io.carRead(0x368)&0xff)!=0x88)return false;
    actual=uint64_t(reference)*n/m;return true;
}
template<class IO> NexusPMIC::Result transition(IO &io,NexusPMIC::Model model,State &s,unsigned index) {
    using namespace NexusPMIC;
    if(index>=Count)return BadArgument;
    if(s.fault)return Faulted;
    if(s.suspended)return NotReady;
    unsigned oldUV=0,core=0;Result r=cpuVoltage(io,model,oldUV);if(r)return r;
    r=coreVoltage(io,model,core);if(r)return r;
    unsigned target=points[index].uv;
    if(target+300000<core)target=core-300000;
    uint8_t code;unsigned rounded=0;
    if(!selector(model,target,code,rounded) || core<coreFloor(rounded))return UnsafeVoltage;
    unsigned voltage=oldUV;
    if(rounded>oldUV) {
        r=setCPUVoltage(io,model,rounded,voltage);
        if(r) {s.uv=0;s.fault=true;return r;}
    }
    unsigned actual=0;
    if(!setClock(io,points[index].hz,actual)) {
        // Do not lower voltage following an unconfirmed clock change. The
        // OSC fallback is safe; a failed mux acknowledgement latches a fault.
        s.hz=actual;s.uv=voltage;s.fault=true;return ClockFailed;
    }
    s.hz=actual;
    if(rounded<voltage) {
        r=setCPUVoltage(io,model,rounded,voltage);
        if(r) {s.uv=0;s.fault=true;return r;}
    }
    s.uv=voltage;return Success;
}
}
#endif
