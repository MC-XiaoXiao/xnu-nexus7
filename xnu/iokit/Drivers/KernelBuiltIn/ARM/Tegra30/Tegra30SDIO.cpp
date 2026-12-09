/* SPDX-License-Identifier: BSD-2-Clause
 * Tegra30 SDMMC3 host. Board wiring is supplied by the device tree.
 */
#include "../../SDIO/IOSDIOHostController.h"
#include "../../SDIO/SDHCIProtocol.h"
#include "Tegra30SDIOHardware.h"
#include <IOKit/IOLib.h>
#include <libkern/c++/OSData.h>
#include <kern/clock.h>

class Tegra30SDIO : public IOSDIOHostController {
    OSDeclareDefaultStructors(Tegra30SDIO)
    IOMemoryMap *maps[5];volatile UInt8 *host;volatile UInt32 *car,*gpio,*pinmux,*pmc;
    IOLock *lock;bool powered,faulted;UInt16 vendor,device;unsigned powerPin,resetPin,powerPad,resetPad;
    static inline void barrier(){__asm__ volatile("dsb sy":::"memory");}
    void cw(unsigned o,UInt32 v){car[o/4]=v;barrier();}
    void pin(unsigned p,unsigned reg,bool value) {
        unsigned o=(p/32)*0x100+((p/8)%4)*4+reg+0x80,bit=p%8;
        gpio[o/4]=(1U<<(bit+8))|(value?1U<<bit:0);barrier();
    }
    bool clock(unsigned divisor) {
        AbsoluteTime timestamp;uint64_t begin,end;
        clock_get_uptime(&timestamp);absolutetime_to_nanoseconds(timestamp,&begin);
        write16(0x2c,0);write16(0x2c,(divisor<<8)|1);
        for(unsigned i=0;i<10000;++i) {if(read16(0x2c)&2){write16(0x2c,(divisor<<8)|5);return true;}IODelay(10);}
        clock_get_uptime(&timestamp);absolutetime_to_nanoseconds(timestamp,&end);
        setProperty("SDIOClockWaitTicks",(UInt64)(end-begin),64);
        // off() clears these registers. Preserve the failing hardware state.
        setProperty("SDIOClockControl",(UInt64)read16(0x2c),32);
        setProperty("SDIOVendorClockControl",(UInt64)read32(0x100),32);
        setProperty("SDIOVendorMiscControl",(UInt64)read32(0x120),32);
        setProperty("SDIOHostVersion",(UInt64)read16(0xfe),32);
        setProperty("SDIOClockSource",(UInt64)car[0x1bc/4],32);
        setProperty("SDIOClockEnable",(UInt64)car[0x18/4],32);
        setProperty("SDIOResetState",(UInt64)car[0x0c/4],32);
        IOLog("[tegra-sdio] clock timeout control=%04x vendor=%08x ticks=%llu\n",read16(0x2c),read32(0x100),end-begin);
        return false;
    }
    IOReturn result(SDIO::Result r) {if(r==SDIO::Success)return kIOReturnSuccess; if(r==SDIO::Invalid)return kIOReturnBadArgument;
        if(r!=SDIO::CardError)faulted=true;return r==SDIO::Timeout?kIOReturnTimeout:kIOReturnIOError;}
    bool initialize();
    void off() {
        if(!host || !gpio)return;
        write16(0x2c,0);write8(0x29,0);pin(resetPin,0x20,false);pin(powerPin,0x20,false);
        cw(0x310,1U<<5);cw(0x334,1U<<5);powered=false;vendor=device=0;
    }
    void releaseResources() {
        if(powered)off();for(unsigned i=0;i<5;++i)if(maps[i]){maps[i]->release();maps[i]=0;}
        host=0;car=gpio=pinmux=pmc=0;if(lock){IOLockFree(lock);lock=0;}
    }
    bool property(IOService *p,const char *key,unsigned &v) {
        OSData *d=OSDynamicCast(OSData,p->getProperty(key));if(!d || d->getLength()!=4)return false;
        v=*(const UInt32 *)d->getBytesNoCopy();return true;
    }
public:
    virtual bool init(OSDictionary *p=0) {
        if(!IOSDIOHostController::init(p))return false;
        bzero(maps,sizeof(maps));host=0;car=gpio=pinmux=pmc=0;lock=0;powered=faulted=false;vendor=device=0;powerPin=resetPin=powerPad=resetPad=0;return true;
    }
    virtual bool start(IOService *p) {
        if(!IOSDIOHostController::start(p))return false;
        unsigned voltage,width;
        if(!property(p,"wlan-power-gpio",powerPin) || !property(p,"wlan-reset-gpio",resetPin) ||
           powerPin>255 || resetPin>255 || powerPin==resetPin ||
           !property(p,"wlan-power-pad",powerPad) || !property(p,"wlan-reset-pad",resetPad) ||
           powerPad>255 || resetPad>255 || powerPad==resetPad ||
           (powerPad>=228 && powerPad<234) || (resetPad>=228 && resetPad<234) ||
           !property(p,"bus-width",width) || width!=4 ||
           !property(p,"sdio-voltage-mv",voltage) || voltage!=1800)return false;
        lock=IOLockAlloc();if(!lock)return false;
        const unsigned minimum[5]={0x1ec,0x338,0x800,0x400,0x44};
        for(unsigned i=0;i<5;++i) {
            maps[i]=p->mapDeviceMemoryWithIndex(i,kIOMapInhibitCache);
            if(!maps[i] || maps[i]->getLength()<minimum[i] || !maps[i]->getVirtualAddress()) {releaseResources();return false;}
        }
        host=(volatile UInt8 *)maps[0]->getVirtualAddress();car=(volatile UInt32 *)maps[1]->getVirtualAddress();
        gpio=(volatile UInt32 *)maps[2]->getVirtualAddress();pinmux=(volatile UInt32 *)maps[3]->getVirtualAddress();pmc=(volatile UInt32 *)maps[4]->getVirtualAddress();
        setProperty("SDIORegisterPhysicalAddress",(UInt64)maps[0]->getPhysicalAddress(),64);
        setProperty("SDIOHostTransport","PIO");registerService();return true;
    }
    virtual void stop(IOService *p){IOLockLock(lock);off();IOLockUnlock(lock);IOSDIOHostController::stop(p);}
    virtual void free(){releaseResources();IOSDIOHostController::free();}
    virtual IOReturn power(bool on) {
        IOLockLock(lock);IOReturn status=kIOReturnSuccess;
        if(!on)off();else if(!powered){faulted=false;if(!initialize()){off();status=kIOReturnIOError;}}
        if(on)setProperty("SDIOLastPowerStatus",(UInt64)(UInt32)status,32);
        IOLockUnlock(lock);return status;
    }
    virtual UInt16 manufacturer() const{return vendor;}
    virtual UInt16 product() const{return device;}
    virtual IOReturn readByte(unsigned fn,unsigned address,UInt8 &byte) {
        IOLockLock(lock);SDIO::SDHCI<Tegra30SDIO> engine(*this);
        IOReturn r=powered && !faulted?result(engine.direct(false,fn,address,byte)):kIOReturnNotReady;IOLockUnlock(lock);return r;
    }
    virtual IOReturn writeByte(unsigned fn,unsigned address,UInt8 byte) {
        IOLockLock(lock);SDIO::SDHCI<Tegra30SDIO> engine(*this);
        IOReturn r=powered && !faulted?result(engine.direct(true,fn,address,byte)):kIOReturnNotReady;IOLockUnlock(lock);return r;
    }
    virtual IOReturn transfer(bool write,unsigned fn,unsigned address,bool increment,void *data,unsigned bytes) {
        if(bytes>32768)return kIOReturnBadArgument;
        IOLockLock(lock);SDIO::SDHCI<Tegra30SDIO> engine(*this);
        IOReturn r=kIOReturnNotReady;
        if(powered && !faulted) {
            SDIO::Result status=engine.bytes(write,fn,address,increment,(UInt8 *)data,bytes);
            if(status!=SDIO::Success) {
                setProperty("SDIOTransferResult",(UInt64)status,32);
                setProperty("SDIOTransferInterrupt",(UInt64)engine.lastInterrupt,32);
                setProperty("SDIOTransferResponse",(UInt64)engine.lastResponse,32);
                setProperty("SDIOTransferFunction",(UInt64)fn,32);
                setProperty("SDIOTransferAddress",(UInt64)address,32);
                setProperty("SDIOTransferBytes",(UInt64)bytes,32);
            }
            r=result(status);
        }
        IOLockUnlock(lock);return r;
    }
    virtual IOReturn setBlockSize(unsigned fn,unsigned size) {
        if(!fn || fn>7 || !size || size>512)return kIOReturnBadArgument;
        IOLockLock(lock);SDIO::SDHCI<Tegra30SDIO> engine(*this);UInt8 b=size&255;
        IOReturn r=kIOReturnNotReady;
        if(powered && !faulted){r=result(engine.direct(true,0,fn*0x100+0x10,b));b=size>>8;if(r==kIOReturnSuccess)r=result(engine.direct(true,0,fn*0x100+0x11,b));}
        IOLockUnlock(lock);return r;
    }
    virtual IOReturn enableFunction(unsigned fn,bool on) {
        if(!fn || fn>7)return kIOReturnBadArgument;
        IOLockLock(lock);IOReturn r=kIOReturnNotReady;
        if(powered && !faulted) {
            SDIO::SDHCI<Tegra30SDIO> engine(*this);UInt8 b=0;
            r=result(engine.direct(false,0,2,b));if(r==kIOReturnSuccess) {
                b=on?(b|(1U<<fn)):(b&~(1U<<fn));r=result(engine.direct(true,0,2,b));
                if(on && r==kIOReturnSuccess) {
                    r=kIOReturnTimeout;for(unsigned i=0;i<1000;++i) {
                        SDIO::Result s=engine.direct(false,0,3,b);if(s!=SDIO::Success){r=result(s);break;}
                        if(b&(1U<<fn)){r=kIOReturnSuccess;break;}IOSleep(1);
                    }
                }
            }
        }IOLockUnlock(lock);return r;
    }
    UInt8 read8(unsigned o){barrier();UInt8 v=host[o];barrier();return v;}
    UInt16 read16(unsigned o){barrier();UInt16 v=*(volatile UInt16 *)(host+o);barrier();return v;}
    UInt32 read32(unsigned o){barrier();UInt32 v=*(volatile UInt32 *)(host+o);barrier();return v;}
    void write8(unsigned o,UInt8 v){host[o]=v;barrier();}
    void write16(unsigned o,UInt16 v){*(volatile UInt16 *)(host+o)=v;barrier();}
    void write32(unsigned o,UInt32 v){*(volatile UInt32 *)(host+o)=v;barrier();}
    void delayMicroseconds(unsigned us){IODelay(us);}
};
OSDefineMetaClassAndStructors(Tegra30SDIO,IOSDIOHostController)

bool Tegra30SDIO::initialize() {
    setProperty("SDIOInitStage","clock-source");
    // Verify PLLP instead of retuning a PLL shared with display and storage.
    static const unsigned crystals[16]={13000000,16800000,0,0,19200000,38400000,0,0,12000000,48000000,0,0,26000000,0,0,0};
    UInt32 pll=car[0xa0/4];unsigned m=pll&31,n=(pll>>8)&1023,p=(pll>>20)&7,osc=crystals[car[0x50/4]>>28];
    if(!m || !osc || !(pll&(1U<<30)) || (pll&(1U<<31)) || UInt64(osc)*n/m/(1U<<p)!=408000000)return false;
    setProperty("SDIOInitStage","board-power");
    cw(0x310,1U<<5);cw(0x330,1U<<5);cw(0x1bc,15);IODelay(2);cw(0x314,1U<<5);
    for(unsigned i=228;i<234;++i) {pinmux[i]=Tegra30SDIOHardware::signalPad(pinmux[i],i==228);barrier();}
    const unsigned sfio[6]={6,7,15,14,13,12};for(unsigned i=0;i<6;++i)pin(sfio[i],0,false);
    // GPIO pinmux for the two WLAN enable lines, set outputs before CNF.
    pinmux[resetPad]=(pinmux[resetPad]&~0x7fU)|3;pinmux[powerPad]=(pinmux[powerPad]&~0x7fU)|3;barrier();
    pin(powerPin,0x20,false);pin(resetPin,0x20,false);
    pin(powerPin,0x10,true);pin(resetPin,0x10,true);pin(powerPin,0,true);pin(resetPin,0,true);
    // Board's external low-power clock uses the un-divided PMC blink output.
    pmc[0x40/4]=0;pmc[0x1c/4]|=1U<<20;pmc[0]|=1U<<7;barrier();
    pin(powerPin,0x20,true);IOSleep(100);pin(resetPin,0x20,true);IOSleep(200);
    setProperty("SDIOInitStage","host-reset");
    write8(0x2f,1);unsigned i;for(i=0;i<1000 && read8(0x2f);++i)IODelay(10);if(i==1000)return false;
    // Tegra has a second clock gate in addition to CAR and SDHCI CLKCON.
    // Enable it after reset; preserve the tap, trim and base-rate fields.
    // PADPIPE must run in SD mode, with the SPI override disabled.
    write8(0x100,(read8(0x100)&~4U)|9U);
    write32(0x34,0x03ff0033);write32(0x38,0);write8(0x2e,14);write8(0x29,0x0b);
    // Internal pad calibration for fixed 1.8 V signalling.
    setProperty("SDIOInitStage","pad-calibration");
    write32(0x1e0,read32(0x1e0)|(1U<<31));IODelay(2);
    write32(0x1e4,(read32(0x1e4)&~0xffffU)|0x7070U|(1U<<29)|(1U<<31));
    for(i=0;i<1000 && (read32(0x1e8)&(1U<<31));++i)IODelay(10);
    if(i==1000)return false;write32(0x1e0,read32(0x1e0)&~(1U<<31));
    setProperty("SDIOInitStage","card-clock");
    // A power-of-two divider also works in the reset SDHCI 2.0 mode.
    if(!clock(64))return false;SDIO::SDHCI<Tegra30SDIO> engine(*this);uint32_t response=0;
    setProperty("SDIOInitStage","card-idle");
    SDIO::Result commandStatus=engine.command(0,0,0,response);
    setProperty("SDIOCommandStatus",(UInt64)commandStatus,32);
    if(commandStatus!=SDIO::Success)return false;
    setProperty("SDIOInitStage","card-ocr");
    commandStatus=engine.command(5,0,2,response);
    setProperty("SDIOCommandStatus",(UInt64)commandStatus,32);
    setProperty("SDIOCardOCR",(UInt64)response,32);
    IOLog("[tegra-sdio] CMD5 status=%u response=%08x\n",commandStatus,response);
    if(commandStatus!=SDIO::Success || ((response>>28)&7)<2)return false;
    UInt32 voltage=response&0x00ffffff;if(!(voltage&0x00300000))return false;
    for(i=0;i<1000;++i) {if(engine.command(5,voltage&0x00300000,2,response)!=SDIO::Success)return false;if(response&0x80000000)break;IOSleep(1);}
    if(i==1000 || engine.command(3,0,0x1a,response)!=SDIO::Success)return false;
    setProperty("SDIOInitStage","card-select");
    UInt32 rca=response&0xffff0000;if(!rca || (response&0xe000))return false;
    if(engine.command(7,rca,0x1b,response)!=SDIO::Success)return false;
    UInt8 b=2;if(engine.direct(true,0,7,b)!=SDIO::Success)return false;write8(0x28,2);
    if(!clock(2))return false;
    setProperty("SDIOInitStage","card-cis");
    unsigned cis=0;for(unsigned j=0;j<3;++j){b=0;if(engine.direct(false,0,9+j,b)!=SDIO::Success)return false;cis|=unsigned(b)<<(j*8);}
    struct Reader {SDIO::SDHCI<Tegra30SDIO> &e;explicit Reader(SDIO::SDHCI<Tegra30SDIO> &v):e(v){}
        bool readByte(unsigned f,unsigned a,UInt8 &v){return e.direct(false,f,a,v)==SDIO::Success;}} reader(engine);
    SDIO::Identity identity;if(!SDIO::readIdentity(reader,cis,identity))return false;
    vendor=identity.vendor;device=identity.device;powered=true;
    setProperty("SDIOVendorID",(UInt64)vendor,32);setProperty("SDIODeviceID",(UInt64)device,32);
    setProperty("SDIOInitStage","ready");return true;
}
