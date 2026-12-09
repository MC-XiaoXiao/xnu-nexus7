/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef NEXUS7_BATTERY_DATA_H
#define NEXUS7_BATTERY_DATA_H
#include <stdint.h>
namespace NexusBattery {
enum { Gauge=0x55, Charger=0x6a, Present=8, Discharging=1, Full=0x200 };
struct Raw {
    uint16_t temperature,voltage,flags,remaining,capacity,current,tte,ttf,cycles,soc;
    uint8_t command,status,input;
};
struct Sample {
    unsigned voltage,remaining,capacity,cycles,soc;
    int amperage,centiC,time;
    bool present,external,capable,charging,full,warn,critical;
};
inline bool decode(const Raw &r,Sample &out) {
    Sample s={};
    s.present=(r.flags&Present)!=0;
    // USB undervoltage is a level bit; its adjacent IRQ latch is not a level.
    // OTG supplies the cable from the battery, so it is not external power.
    s.external=!(r.input&1) && !(r.command&0x10);
    s.capable=s.external && !(r.command&4) && !(r.status&0x48);
    s.time=-1;
    if (s.present) {
        if (r.soc>100 || !r.capacity || r.capacity>10000 || r.remaining>r.capacity ||
            r.voltage<2000 || r.voltage>6000 || r.temperature<1731 || r.temperature>3731)
            return false;
        s.soc=r.soc;s.remaining=r.remaining;s.capacity=r.capacity;
        s.voltage=r.voltage;s.cycles=r.cycles;
        s.amperage=r.current<0x8000?r.current:(int)r.current-65536;
        s.centiC=(int)r.temperature*10-27315;
        s.full=(r.flags&Full)!=0;
        s.charging=s.capable && (r.status&1) && (r.status&6) &&
            !(r.flags&Discharging) && s.amperage>0 && !s.full;
        if (s.charging && r.ttf!=0xffff) s.time=r.ttf;
        else if (s.amperage<0 && r.tte!=0xffff) s.time=r.tte;
        else if (s.full) s.time=0;
        s.warn=s.amperage<0 && ((r.flags&4) || s.soc<=10);
        s.critical=s.amperage<0 && ((r.flags&2) || s.soc<=3);
    }
    out=s;return true;
}
// A failed transaction never exposes a partly updated snapshot.
template<class Bus> bool sample(Bus &bus,Sample &out) {
    Raw r={};
    const uint8_t regs[]={6,8,10,0x10,0x12,0x14,0x16,0x18,0x2a,0x2c};
    uint16_t words[10];
    for (unsigned i=0;i<10;++i) {
        uint8_t bytes[2];if (!bus.readRegister(Gauge,regs[i],bytes,2)) return false;
        words[i]=bytes[0]|((uint16_t)bytes[1]<<8);
    }
    r.temperature=words[0];r.voltage=words[1];r.flags=words[2];r.remaining=words[3];
    r.capacity=words[4];r.current=words[5];r.tte=words[6];r.ttf=words[7];r.cycles=words[8];r.soc=words[9];
    if (!bus.readRegister(Charger,0x30,&r.command,1) ||
        !bus.readRegister(Charger,0x3d,&r.status,1) || !bus.readRegister(Charger,0x39,&r.input,1)) return false;
    // Check presence/full/discharge flags again to reject a mixed transition.
    uint8_t flags[2];if (!bus.readRegister(Gauge,10,flags,2)) return false;
    if (((flags[0]|((uint16_t)flags[1]<<8))^r.flags)&(Present|Discharging|Full)) return false;
    return decode(r,out);
}
}
#endif
