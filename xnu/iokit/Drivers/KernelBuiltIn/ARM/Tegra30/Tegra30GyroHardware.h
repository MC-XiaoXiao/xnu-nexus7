/* SPDX-License-Identifier: BSD-2-Clause
 * Grouper I2C3 packet transport and MPU6050 register protocol. The IO boundary
 * is injectable; tests exercise these same transactions without physical MMIO.
 */
#ifndef TEGRA30_GYRO_HARDWARE_H
#define TEGRA30_GYRO_HARDWARE_H
#include "Nexus7Gyro.h"
namespace NexusGyro {
inline void mmioBarrier() {
#if defined(__arm__)
    __asm__ volatile("dsb sy" ::: "memory");
#else
    __sync_synchronize();
#endif
}
enum { I2C=0,CAR=1,Pinmux=2,Complete=0x80,TransferError=0x3c };
struct SavedBus {
    uint32_t source,pads[PinCount];bool enabled,reset,valid;
    SavedBus():source(0),enabled(false),reset(false),valid(false) {for (unsigned i=0;i<PinCount;++i) pads[i]=0;}
};
template<class IO> void resetBus(IO &io) {
    io.write(CAR,0x310,8);io.delayUS(2);io.write(CAR,0x314,8);io.delayUS(2);
    io.write(I2C,0,0x2c00);io.write(I2C,0x6c,3);
    io.write(I2C,0x20,io.read(I2C,0x20)|6);
    io.write(I2C,0x2c,0xfc);io.write(I2C,0x30,0);
    io.write(I2C,0x64,0);io.write(I2C,0x68,0xff);
}
template<class IO> bool prepareBus(IO &io,SavedBus &saved) {
    const uint32_t crystals[16]={13000000,16800000,0,0,19200000,38400000,0,0,12000000,48000000,0,0,26000000,0,0,0};
    uint32_t pll=io.read(CAR,0xa0),ref=crystals[io.read(CAR,0x50)>>28];
    unsigned m=pll&31,n=(pll>>8)&1023,p=(pll>>20)&7;
    if (!m || !ref || !(pll&(1U<<30)) || (pll&(1U<<31)) || uint64_t(ref)*n/m/(1U<<p)!=408000000) return false;
    for (unsigned i=0;i<PinCount;++i) {
        uint32_t v=io.read(Pinmux,Pads[i]);
        uint32_t required=i<2?(v&~0x7fU)|0x60:inputPad(v);
        if ((v&0x80) && required!=v) return false;
    }
    if (!saved.valid) {
        saved.source=io.read(CAR,0x1b8);saved.enabled=(io.read(CAR,0x18)&8)!=0;
        saved.reset=(io.read(CAR,0x0c)&8)!=0;
        for (unsigned i=0;i<PinCount;++i) saved.pads[i]=io.read(Pinmux,Pads[i]);
        saved.valid=true;
    }
    io.write(CAR,0x310,8);io.write(CAR,0x330,8);
    io.write(CAR,0x1b8,509); // PLLP / 510 / 8 = 100 kHz, board I2C3 rate.
    for (unsigned i=0;i<2;++i) io.write(Pinmux,Pads[i],(io.read(Pinmux,Pads[i])&~0x7fU)|0x60);
    io.write(Pinmux,Pads[2],inputPad(io.read(Pinmux,Pads[2])));
    if (!io.selectSFIO()) return false; // GPIO provider owns bus pins and INT.
    resetBus(io);return true;
}
template<class IO> void restoreBus(IO &io,SavedBus &saved) {
    if (!saved.valid) return;
    io.write(CAR,0x310,8);io.write(CAR,0x1b8,saved.source);
    for (unsigned i=0;i<PinCount;++i) io.write(Pinmux,Pads[i],saved.pads[i]);
    io.write(CAR,saved.reset?0x310:0x314,8);
    if (!saved.enabled) io.write(CAR,0x334,8);
    saved.valid=false;
}
template<class IO> bool flush(IO &io) {
    io.write(I2C,0x68,0xff);io.write(I2C,0x5c,3);
    for (unsigned n=0;n<1000;++n) {
        if (!(io.read(I2C,0x5c)&3)) return ((io.read(I2C,0x60)>>4)&15)>=4;
        io.delayUS(10);
    }
    return false;
}
template<class IO> bool complete(IO &io) {
    for (unsigned n=0;n<1000;++n) {
        unsigned status=io.read(I2C,0x68);
        if (status&TransferError) return false;
        if (status&Complete) {io.write(I2C,0x68,status);return true;}
        io.delayUS(10);
    }
    return false;
}
template<class IO> bool writeRegister(IO &io,uint8_t reg,uint8_t value) {
    if (!flush(io)) {resetBus(io);return false;}
    io.write(I2C,0x50,0x12010);io.write(I2C,0x50,1);
    io.write(I2C,0x50,(Address<<1)|(1U<<17));
    io.write(I2C,0x50,reg|(uint32_t(value)<<8));
    if (complete(io)) return true;
    resetBus(io);return false;
}
template<class IO> bool readRegister(IO &io,uint8_t reg,uint8_t *bytes,unsigned count) {
    if (!bytes || !count || count>8) return false;
    if (!flush(io)) {resetBus(io);return false;}
    // Register pointer, repeated START, then a bounded read. Packet completion
    // is distinct from all-packets completion while the repeated START is held.
    io.write(I2C,0x50,0x12010);io.write(I2C,0x50,0);
    io.write(I2C,0x50,(Address<<1)|(1U<<17)|(1U<<16));io.write(I2C,0x50,reg);
    if (!complete(io)) {resetBus(io);return false;}
    io.write(I2C,0x68,0xff);
    io.write(I2C,0x50,0x22010);io.write(I2C,0x50,count-1);
    io.write(I2C,0x50,(Address<<1)|(1U<<19)|(1U<<17));
    uint8_t result[8];unsigned done=0;
    for (unsigned n=0;n<1000;++n) {
        unsigned status=io.read(I2C,0x68);
        if (status&TransferError) break;
        while (done<count && (io.read(I2C,0x60)&15)) {
            uint32_t word=io.read(I2C,0x54);unsigned amount=count-done;if (amount>4) amount=4;
            for (unsigned i=0;i<amount;++i) result[done++]=(word>>(i*8))&255;
        }
        if (done==count && (status&Complete)) {
            io.write(I2C,0x68,status);for (unsigned i=0;i<count;++i) bytes[i]=result[i];return true;
        }
        io.delayUS(10);
    }
    resetBus(io);return false;
}
template<class IO> bool verifyRegister(IO &io,uint8_t reg,uint8_t value) {
    uint8_t readback=0;return writeRegister(io,reg,value) && readRegister(io,reg,&readback,1) && readback==value;
}
template<class IO> bool sleep(IO &io) {
    bool off=writeRegister(io,0x38,0);bool asleep=writeRegister(io,0x6b,0x41);return off && asleep;
}
template<class IO> bool configure(IO &io,unsigned us,unsigned range) {
    int bits=rangeBits(range);if (bits<0 || us!=interval(us)) return false;
    if (!us) return sleep(io);
    if (!verifyRegister(io,0x38,0) || !verifyRegister(io,0x6b,1)) return false;
    io.delayUS(50000); // MPU6050 gyro settling after sleep, >=30 ms.
    return verifyRegister(io,0x6c,0x38) && // Accelerometer standby; gyro XYZ on.
        verifyRegister(io,0x23,0) && verifyRegister(io,0x6a,0) && // No FIFO/DMP/I2C master firmware.
        verifyRegister(io,0x1a,2) && verifyRegister(io,0x1b,unsigned(bits)<<3) &&
        verifyRegister(io,0x19,us/1000-1) && verifyRegister(io,0x37,0x20) && verifyRegister(io,0x38,1);
}
template<class IO> bool initialize(IO &io,unsigned us,unsigned range) {
    uint8_t who=0;
    if (!readRegister(io,0x75,&who,1) || who!=0x68 || !writeRegister(io,0x6b,0x80)) return false;
    io.delayUS(100000);
    if (!readRegister(io,0x75,&who,1) || who!=0x68) return false;
    return configure(io,us,range);
}
enum ReadResult {ReadError,NoData,NewData};
template<class IO> ReadResult sample(IO &io,unsigned range,Sample &out) {
    uint8_t status=0,bytes[8];
    if (!readRegister(io,0x3a,&status,1)) return ReadError;
    if (!(status&1)) return NoData;
    // One burst latches the temperature and all three gyro output registers.
    if (!readRegister(io,0x41,bytes,8)) return ReadError;
    out=decode(bytes,range);return NewData;
}
}
#endif
