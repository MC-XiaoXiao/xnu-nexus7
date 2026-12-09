/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef NEXUS7_GYRO_H
#define NEXUS7_GYRO_H
#include <stdint.h>
namespace NexusGyro {
enum { Address=0x68, UsagePage=0xff00, Usage=9, MinimumUS=5000, MaximumUS=256000, PinCount=3 };
static const unsigned Pins[PinCount]={217,218,185}; // I2C3 PBB1/PBB2, MPU INT PX1.
static const unsigned Pads[PinCount]={0x290,0x294,0x36c};
inline uint32_t inputPad(uint32_t v) {return (v&~0x3cU)|0x30U;}
inline unsigned interval(unsigned us) {
    if (!us) return 0;
    if (us<MinimumUS) us=MinimumUS;
    if (us>MaximumUS) us=MaximumUS;
    return ((us+999)/1000)*1000;
}
inline int rangeBits(unsigned range) {
    switch (range) {case 250:return 0;case 500:return 1;case 1000:return 2;case 2000:return 3;}
    return -1;
}
inline int signedWord(const uint8_t *p) {
    unsigned v=(unsigned(p[0])<<8)|p[1];return v&0x8000?int(v)-65536:int(v);
}
// The documented sensitivity at 2000 dps is 16.4 LSB/dps (not 16).
// pi is represented with eight decimals; use signed 64-bit intermediates,
// including before negating a raw -32768 sample. No kernel floating point.
inline int32_t radians(int raw,unsigned range) {
    const unsigned sensitivity10[4]={1310,655,328,164};
    int bits=rangeBits(range);if (bits<0) return 0;
    int64_t n=int64_t(raw)*314159265LL*65536*10;
    int64_t d=int64_t(sensitivity10[bits])*180*100000000LL;
    return int32_t(n>=0?(n+d/2)/d:-((-n+d/2)/d));
}
struct Sample {int32_t x,y,z;int temperature;};
inline Sample decode(const uint8_t *bytes,unsigned range) {
    Sample s;
    s.temperature=3653+signedWord(bytes)*100/340; // centi-degrees Celsius.
    s.x=radians(signedWord(bytes+4),range);
    s.y=radians(signedWord(bytes+2),range);
    s.z=radians(-signedWord(bytes+6),range);
    return s;
}
}
#endif
