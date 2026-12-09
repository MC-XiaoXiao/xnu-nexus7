/* SPDX-License-Identifier: BSD-2-Clause
 * CAR offsets/muxes: NVIDIA Tegra30 clock definitions and U-Boot clock.c.
 * MMIO is supplied by the backend; no host1x command or GPU reset is issued.
 */
#ifndef TEGRA30_LCD_CLOCK_H
#define TEGRA30_LCD_CLOCK_H
#include <stdint.h>
namespace TegraLCD {
enum RegisterBank { DC=0,CAR=1,GPIO=2,Pinmux=3,PWM=4,BankCount=5 };
enum { DisplayClock=1U<<27,HostClock=1U<<28,PWMClock=1U<<17,
       PLLEnable=1U<<30,PLLLock=1U<<27,PLLBypass=1U<<31 };
inline uint32_t oscillator(uint32_t control) {
    const uint32_t rates[16]={13000000,16800000,0,0,19200000,38400000,0,0,
                             12000000,48000000,0,0,26000000,0,0,0};
    return rates[control>>28];
}
inline uint32_t pllRate(uint32_t value,uint32_t ref) {
    unsigned m=value&31,n=(value>>8)&1023,p=(value>>20)&7;
    if(!m || !ref || !(value&PLLEnable) || (value&PLLBypass))return 0;
    return (uint64_t)ref*n/m/(1U<<p);
}
inline bool divider(uint32_t parent,uint32_t desired,unsigned &value,uint32_t &actual) {
    if(!parent || !desired)return false;
    uint64_t ratio=((uint64_t)parent+desired/2)/desired;
    if(ratio<2 || ratio>257)return false;
    value=(unsigned)ratio-2;actual=parent/(value+2);
    uint32_t delta=actual>desired?actual-desired:desired-actual;
    return (uint64_t)delta*1000<=((uint64_t)desired*10); // within 1 percent
}
struct ClockState {
    bool accessible,pwmReady;
    unsigned shiftDivider;
    uint32_t pixelRate,pwmRate;
    void reset() {accessible=pwmReady=false;shiftDivider=0;pixelRate=pwmRate=0;}
};
template<class IO> uint32_t pllReference(IO &io) {
    uint32_t osc=io.readBank(CAR,0x50);
    unsigned div=(osc>>26)&3;
    return div<3?oscillator(osc)/(1U<<div):0;
}
template<class IO> bool waitBit(IO &io,unsigned bank,unsigned offset,uint32_t mask,
                               bool on,unsigned microseconds) {
    for(unsigned i=0;i<microseconds;i+=10) {
        if(bool(io.readBank(bank,offset)&mask)==on)return true;
        io.delayUS(10);
    }
    return bool(io.readBank(bank,offset)&mask)==on;
}
template<class IO> bool enablePWM(IO &io,ClockState &s) {
    uint32_t source=io.readBank(CAR,0x110),ref=pllReference(io),parent=0;
    bool active=(io.readBank(CAR,0x10)&PWMClock) && !(io.readBank(CAR,4)&PWMClock);
    if(!active) {
        parent=pllRate(io.readBank(CAR,0xa0),ref);
        if(parent) {
            unsigned div=(unsigned)(((uint64_t)parent*2+24000000)/48000000)-2;
            if(div>255)return false;
            source=(source&~0x300000ffU)|div;
        } else {
            parent=oscillator(io.readBank(CAR,0x50));
            source=(source&~0x300000ffU)|(3U<<28);
        }
        io.writeBank(CAR,0x110,source);
        io.writeBank(CAR,0x320,PWMClock);
        io.delayUS(2);io.writeBank(CAR,0x304,PWMClock);
    }
    switch((source>>28)&3) {
    case 0:parent=pllRate(io.readBank(CAR,0xa0),ref);break;
    case 1:parent=pllRate(io.readBank(CAR,0x80),ref);break;
    case 2:parent=32768;break;
    case 3:parent=oscillator(io.readBank(CAR,0x50));break;
    }
    s.pwmRate=(uint64_t)parent*2/((source&255)+2);
    s.pwmReady=s.pwmRate>=5120000 && waitBit(io,CAR,4,PWMClock,false,1000);
    return s.pwmReady;
}
template<class IO> bool enableClocks(IO &io,ClockState &s,uint32_t desired) {
    if(!enablePWM(io,s))return false;
    uint32_t ref=pllReference(io),pll=io.readBank(CAR,0xd0);
    if(!ref)return false;
    if(!(pll&PLLLock) || !divider(pllRate(pll,ref),desired,s.shiftDivider,s.pixelRate)) {
        // PLLD can also feed DISPLAY2, HDMI and DSI. Do not retune their parent.
        if((io.readBank(CAR,0x10)&(1U<<26)) ||
           (io.readBank(CAR,0x14)&((1U<<19)|(1U<<16))) ||
           (io.readBank(CAR,0x18)&(1U<<18)))return false;
        // Choose a VCO in 500..1000 MHz. Native 68 MHz uses 816 MHz / 12.
        // A measured boot mode can also be reconstructed after PLL context loss.
        uint64_t target=(uint64_t)desired*12;
        if(target<500000000 || target>1000000000)return false;
        unsigned m=0,n=0;uint64_t best=~0ULL;
        for(unsigned candidate=1;candidate<=31;++candidate) {
            uint64_t product=target*candidate;
            unsigned feedback=(unsigned)((product+ref/2)/ref);
            uint64_t actual=(uint64_t)ref*feedback/candidate;
            uint64_t delta=actual>target?actual-target:target-actual;
            if(ref/candidate>=1000000 && ref/candidate<=6000000 &&
               feedback && feedback<=1023 && actual>=500000000 && actual<=1000000000 && delta<best) {
                m=candidate;n=feedback;best=delta;
            }
        }
        if(!m)return false;
        io.writeBank(CAR,0xd0,pll&~PLLEnable);
        uint32_t misc=io.readBank(CAR,0xdc);
        io.writeBank(CAR,0xdc,(misc&~0xff0U)|(12U<<8)|(1U<<4)|(1U<<22)|(1U<<30));
        pll=(pll&~(PLLBypass|PLLEnable|(7U<<20)|(1023U<<8)|31U))|PLLEnable|(n<<8)|m;
        io.writeBank(CAR,0xd0,pll);
        if(!waitBit(io,CAR,0xd0,PLLLock,true,10000))return false;
        if(!divider(pllRate(pll,ref),desired,s.shiftDivider,s.pixelRate))return false;
    }
    io.writeBank(CAR,0xdc,io.readBank(CAR,0xdc)|(1U<<30)); // PLLD_OUT0 gate
    if(!(io.readBank(CAR,0x10)&HostClock)) {
        uint32_t parent=pllRate(io.readBank(CAR,0xa0),ref);
        uint32_t source=io.readBank(CAR,0x180)&~0xc00000ffU;
        io.writeBank(CAR,0x180,source|(parent?2U:(3U<<30)));
        io.writeBank(CAR,0x320,HostClock);
    }
    // Shared host1x is only enabled/deasserted. Never reset it or gate it on exit.
    io.writeBank(CAR,0x304,HostClock);
    io.writeBank(CAR,0x138,(io.readBank(CAR,0x138)&~0xe0000000U)|(2U<<29));
    io.writeBank(CAR,0x320,DisplayClock);
    io.delayUS(20);io.writeBank(CAR,0x304,DisplayClock);io.delayUS(10);
    s.accessible=!(io.readBank(CAR,4)&DisplayClock) &&
        (io.readBank(CAR,0x10)&(DisplayClock|HostClock))==(DisplayClock|HostClock);
    return s.accessible;
}
template<class IO> bool disableClocks(IO &io,ClockState &s) {
    // A private DISPLAY1 reset also bounds failure recovery from a stuck scanout.
    io.writeBank(CAR,0x300,DisplayClock);
    if(!waitBit(io,CAR,4,DisplayClock,true,1000))return false;
    s.accessible=false;io.writeBank(CAR,0x324,DisplayClock);
    // PLLD, PWM and host1x are shared roots: leave them available to other clients.
    return true;
}
}
#endif
