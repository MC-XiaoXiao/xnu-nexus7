/* SPDX-License-Identifier: BSD-2-Clause
 * Grouper RGB -> SN75LVDS83B -> 800x1280 LVDS panel.
 * GPIO rails and PWM0 follow tegra30-asus-grouper-common.dtsi. These are fixed
 * board rails; no PMIC voltage or shared CPU/DRAM supply is reprogrammed.
 */
#ifndef NEXUS7_LCD_PANEL_H
#define NEXUS7_LCD_PANEL_H
#include "Tegra30LCDClock.h"
#include <IOKit/IOReturn.h>
namespace Nexus7LCD {
// PH3 (59) belongs to ELAN touch. The backlight's 5V parent is always on.
enum { PanelRail=177,BridgeEnable=110,BacklightEnable=58,PWMPin=56 };
inline unsigned gpioOffset(unsigned pin,unsigned reg) {
    return (pin/32)*0x100+((pin/8)%4)*4+reg;
}
template<class IO> void gpioBit(IO &io,unsigned pin,unsigned reg,bool value) {
    unsigned bit=pin%8;
    // Tegra30 masked aliases update a single pin without racing adjacent users.
    io.writeBank(TegraLCD::GPIO,gpioOffset(pin,reg+0x80),(1U<<(bit+8))|(value?1U<<bit:0));
}
template<class IO> void pad(IO &io,unsigned index,int mux,bool input) {
    unsigned offset=index*4;
    uint32_t old=io.readBank(TegraLCD::Pinmux,offset);
    uint32_t value=(old&~0x3cU)|(input?1U<<5:0);
    if(mux>=0)value=(value&~3U)|(unsigned)mux;
    io.writeBank(TegraLCD::Pinmux,offset,value);
}
template<class IO> bool output(IO &io,unsigned pin,bool high) {
    if(pin!=PanelRail && pin!=BridgeEnable && pin!=BacklightEnable)return false;
    gpioBit(io,pin,0x20,high);gpioBit(io,pin,0x10,true);gpioBit(io,pin,0,true);
    unsigned index=pin==PanelRail?66:pin==BridgeEnable?34:134;
    pad(io,index,-1,false);
    unsigned bit=1U<<(pin%8);
    return (io.readBank(TegraLCD::GPIO,gpioOffset(pin,0))&bit) &&
        (io.readBank(TegraLCD::GPIO,gpioOffset(pin,0x10))&bit) &&
        bool(io.readBank(TegraLCD::GPIO,gpioOffset(pin,0x20))&bit)==high;
}
struct Panel {
    bool ready,powered;
    uint32_t pwmDivider;
    void reset() {ready=powered=false;pwmDivider=0;}
    template<class IO> bool prepare(IO &io,uint32_t pwmRate,bool adopted) {
        uint64_t cycles=((uint64_t)pwmRate*50000+128000000000ULL)/256000000000ULL;
        if(!cycles || cycles>8192)return false;
        pwmDivider=(uint32_t)cycles-1;ready=true;
        if(!adopted) {
            // Keep light and LVDS transmission disabled while changing pad modes.
            io.writeBank(TegraLCD::PWM,0,0);
            const unsigned controls[3]={PanelRail,BridgeEnable,BacklightEnable};
            const unsigned pads[3]={66,34,134}; // LCD_M1, LCD_DC0, GMI_AD10
            for(unsigned i=0;i<3;++i) {
                if(!output(io,controls[i],false))return false;
                pad(io,pads[i],-1,false);
            }
            pad(io,132,0,false); // GMI_AD8_PH0 mux0=PWM0
            gpioBit(io,PWMPin,0,false);
            for(unsigned i=37;i<=64;++i)pad(io,i,0,true); // PCLK/DE/HS/VS and D0..23
            const unsigned signalPins[4]={11,73,75,76};
            for(unsigned i=0;i<4;++i)gpioBit(io,signalPins[i],0,false);
            for(unsigned i=32;i<48;++i)gpioBit(io,i,0,false);
            for(unsigned i=96;i<104;++i)gpioBit(io,i,0,false);
        }
        ready=true;powered=adopted;return true;
    }
    template<class IO> IOReturn power(IO &io,bool on) {
        if(!ready && on)return kIOReturnNotReady;
        if(on) {
            if(!output(io,PanelRail,true))return kIOReturnIOError;
            io.delayMS(300); // Grouper regulator-enable-ramp-delay, 300000 us
            if(!output(io,BridgeEnable,true))return kIOReturnIOError;
            io.delayMS(50);powered=true;
        } else {
            bool ok=output(io,BridgeEnable,false);
            io.delayMS(5);
            ok=output(io,PanelRail,false) && ok;
            io.delayMS(20);
            if(!ok)return kIOReturnIOError;
            powered=false;
        }
        return kIOReturnSuccess;
    }
    template<class IO> IOReturn brightness(IO &io,uint32_t level) {
        if(level>65535)return kIOReturnBadArgument;
        if(!level) {
            // Also usable to unwind a partial prepare, before ready is published.
            bool ok=output(io,BacklightEnable,false);
            if(ready)io.writeBank(TegraLCD::PWM,0,0);
            return ok?kIOReturnSuccess:kIOReturnIOError;
        }
        if(!ready || !powered)return kIOReturnNotReady;
        uint32_t ticks=((uint64_t)level*256+32767)/65535;
        if(!ticks)ticks=1;
        io.writeBank(TegraLCD::PWM,0,(1U<<31)|(ticks<<16)|pwmDivider);
        if(!output(io,BacklightEnable,true))return kIOReturnIOError;
        return kIOReturnSuccess;
    }
};
}
#endif
