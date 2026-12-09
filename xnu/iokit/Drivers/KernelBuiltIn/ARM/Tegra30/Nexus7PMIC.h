/* SPDX-License-Identifier: BSD-2-Clause
 * Register facts: NVIDIA Grouper board data, MAX77663 and TPS65911 drivers.
 * A board profile selects the model; an address ACK alone is not a chip ID.
 */
#ifndef NEXUS7_PMIC_H
#define NEXUS7_PMIC_H
#include <stdint.h>
namespace NexusPMIC {
enum Model {Unconfigured=0,Max77663=1,TPS65911=2};
// Grouper's documented board straps: PK2 MODEM_ID, PK3 PMIC_ID. Accept
// only the GPIO-input setup established by SPL; detection never changes it.
inline Model grouperModel(uint32_t function,uint32_t output,uint32_t input) {
    if((function&12)!=12 || (output&12))return Unconfigured;
    switch(input&12) {
    case 0:case 4:return Max77663;
    case 8:return TPS65911;
    default:return Unconfigured;
    }
}
enum Result {Success=0,BadArgument,NotReady,IOError,VerifyFailed,UnsafeVoltage,ClockFailed,Faulted};
inline unsigned address(Model m) {return m==Max77663?0x3c:m==TPS65911?0x2d:0;}
inline bool voltageCode(Model m,unsigned uv,unsigned limit,uint8_t &code,unsigned &actual) {
    unsigned base=m==Max77663?600000:562500;
    if((m!=Max77663 && m!=TPS65911) || uv<800000 || uv>limit)return false;
    unsigned n=(uv-base+12499)/12500;
    if(n<3 || n>64)return false;
    code=(uint8_t)n;actual=base+n*12500;return true;
}
inline bool selector(Model m,unsigned uv,uint8_t &code,unsigned &actual) {
    return voltageCode(m,uv,1250000,code,actual);
}
template<class IO> Result cpuVoltage(IO &io,Model m,unsigned &uv,uint8_t *active=0) {
    if(!address(m))return NotReady;
    uint8_t state=0,code=0,reg=m==Max77663?0x16:0x28;
    if(!io.read8(address(m),m==Max77663?0x1d:0x27,state))return IOError;
    // Grouper SD0 is driven by EN2 (CPU_PWRREQ). NVIDIA deliberately sets
    // SD0's software mode to zero in that configuration; it is not an Off
    // indication for the rail powering this running CPU.
    if(m==TPS65911 && !(state&1))return NotReady;
    if(!io.read8(address(m),reg,code))return IOError;
    if(m==TPS65911 && (code&0x80)) {
        reg=0x29;if(!io.read8(address(m),reg,code))return IOError;
    }
    if(code<3 || code>64)return VerifyFailed;
    unsigned value=(m==Max77663?600000:562500)+code*12500;
    if(value<800000 || value>1400000)return UnsafeVoltage;
    uv=value;if(active)*active=reg;return Success;
}
template<class IO> Result coreVoltage(IO &io,Model m,unsigned &uv) {
    uint8_t code=0;
    if(m==Max77663) {
        if(!io.read8(0x3c,0x17,code))return IOError;
        // SD1 has a different base and 6-bit selector from SD0. Upper bits
        // are not voltage bits. See NVIDIA MAX77663 REGULATOR_SD(SD1).
        uv=800000+(code&0x3f)*12500;
    } else if(m==TPS65911) {
        // The TI Grouper profile has TPS62361 VSEL1/VSEL0 strapped high.
        if(!io.read8(0x60,3,code))return IOError;
        uv=500000+(code&0x7f)*10000;
    } else return NotReady;
    return uv>=950000 && uv<=1350000?Success:UnsafeVoltage;
}
template<class IO> Result setCPUVoltage(IO &io,Model m,unsigned requested,unsigned &actual) {
    uint8_t code=0;unsigned target=0,current=0;
    if(!selector(m,requested,code,target))return BadArgument;
    uint8_t reg=0;Result r=cpuVoltage(io,m,current,&reg);if(r)return r;
    // Every step is <=100mV, including large boot-to-policy changes. A read
    // after each write confirms which selector the PMIC actually applied.
    while(current!=target) {
        unsigned next=current<target?(target-current>100000?current+100000:target):
            (current-target>100000?current-100000:target);
        // A boot loader may have left a higher voltage than our policy uses.
        // Intermediate downward steps may exceed the policy ceiling, while
        // staying within the already validated hardware selector range.
        unsigned encoded=0;if(!voltageCode(m,next,1400000,code,encoded))return BadArgument;
        if(!io.write8(address(m),reg,code))return IOError;
        unsigned delta=encoded>current?encoded-current:current-encoded;
        io.delayUS((delta+4999)/5000+50);
        unsigned readback=0;uint8_t active=0;r=cpuVoltage(io,m,readback,&active);
        if(r)return r;
        if(active!=reg || readback!=encoded)return VerifyFailed;
        current=readback;
    }
    actual=current;return Success;
}
template<class IO> Result powerOff(IO &io,Model m) {
    if(!address(m))return NotReady;
    uint8_t value=0;uint8_t reg=m==Max77663?0x41:0x3f;
    if(!io.read8(address(m),reg,value))return IOError;
    if(m==Max77663) {
        // NVIDIA's Grouper/MAX77663 profile uses SFT_RST for global shutdown.
        // SFT_RST and PWR_OFF must never be asserted simultaneously.
        value=(value&~0x82U)|0x80U;
    } else {
        // Select sequenced power-off before clearing DEV_ON. Preserve all
        // unrelated fields, and keep DEV_OFF_RST clear (that requests reboot).
        if(!io.write8(0x2d,0x3f,value|0x80))return IOError;
        value=(value|0x81U)&~0x0cU;
    }
    return io.write8(address(m),reg,value)?Success:IOError;
}
}
#endif
