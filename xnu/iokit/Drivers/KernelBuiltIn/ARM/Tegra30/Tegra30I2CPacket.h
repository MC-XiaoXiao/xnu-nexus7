/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef TEGRA30_I2C_PACKET_H
#define TEGRA30_I2C_PACKET_H
#include "Tegra30I2CGPIO.h"
namespace NexusI2C5 {
inline void mmioBarrier() {
#if defined(__arm__)
    __asm__ volatile("dsb sy" ::: "memory");
#else
    __sync_synchronize();
#endif
}

enum { I2C=0,CAR=1,GPIO=2,Pinmux=3 };
template<class IO> void acknowledgeStatus(IO &io) {
    // Match the observed state. Grouper latches NO_ACK when software writes
    // that bit while it is not pending (also reproduced on the touch bus).
    const uint32_t status=io.read(I2C,0x68);io.write(I2C,0x68,status);
}
template<class IO> void reset(IO &io) {
    io.write(CAR,0x308,1U<<15);io.delayUS(2);io.write(CAR,0x30c,1U<<15);io.delayUS(2);
    io.write(I2C,0,0x0c00);io.write(I2C,0x20,io.read(I2C,0x20)|4U);io.write(I2C,0x6c,0);
    io.write(I2C,0x64,0);acknowledgeStatus(io);
}
template<class IO> bool prepare(IO &io) {
    const uint32_t crystals[16]={13000000,16800000,0,0,19200000,38400000,0,0,12000000,48000000,0,0,26000000,0,0,0};
    uint32_t pll=io.read(CAR,0xa0),osc=io.read(CAR,0x50)>>28;
    unsigned m=pll&31,n=(pll>>8)&1023,p=(pll>>20)&7;
    if (!m || !(pll&(1U<<30)) || (pll&(1U<<31)) || !crystals[osc] ||
        (uint64_t)crystals[osc]*n/m/(1U<<p)!=408000000) return false;
    io.write(CAR,0x328,1U<<15);
    io.write(CAR,0x128,253); // Explicit 200 kHz U-Boot setting on this board.
    reset(io); // Release reset before configuring the power-I2C pads.
    for (unsigned pad=173;pad<=174;++pad) {
        uint32_t value=io.read(Pinmux,pad*4);
        if ((value&0x7fU)!=0x60) io.write(Pinmux,pad*4,(value&~0x7fU)|0x60);
    }
    // PZ6/PZ7 SFIO, masked GPIO configuration write (bank 6, port 1).
    if (io.read(GPIO,0x604)&0xc0U) {
        NexusGPIO::function(io,206,false);NexusGPIO::function(io,207,false);
    }
    return true;
}
template<class IO> bool readPacketRegister(IO &io,unsigned slave,uint8_t reg,uint8_t *bytes,unsigned count,uint32_t *error=0) {
    if (error) *error=0;
    if (slave>127 || !bytes || !count || count>2) return false;
    acknowledgeStatus(io);io.write(I2C,0x5c,3);
    unsigned budget=1000;
    while ((io.read(I2C,0x5c)&3) && budget) {--budget;io.delayUS(10);}
    if (!budget || ((io.read(I2C,0x60)>>4)&15)<7) {if (error) *error=0x10000000|io.read(I2C,0x60);reset(io);return false;}
    // Complete the register-pointer packet before submitting the read packet.
    // Repeated START retains ownership of the bus between the two packets.
    io.write(I2C,0x50,0x10010);io.write(I2C,0x50,0);
    io.write(I2C,0x50,(slave<<1)|(1U<<16));io.write(I2C,0x50,reg);
    bool pointerDone=false;
    for (budget=1000;budget;--budget) {
        uint32_t status=io.read(I2C,0x68);
        if (status&0x3c) {if (error) *error=status|(io.read(I2C,0x58)<<8);reset(io);return false;}
        if (((io.read(I2C,0x60)>>4)&15)==8 && (status&0x80)) {pointerDone=true;break;}
        io.delayUS(10);
    }
    if (!pointerDone) {if (error) *error=0x20000000;reset(io);return false;}
    acknowledgeStatus(io);
    io.write(I2C,0x50,0x10010);io.write(I2C,0x50,count-1);
    io.write(I2C,0x50,(slave<<1)|1U|(1U<<19));
    uint32_t word=0;bool received=false;
    for (budget=1000;budget;--budget) {
        uint32_t status=io.read(I2C,0x68);
        if (status&0x3c) {if (error) *error=status|(io.read(I2C,0x58)<<8)|0x40000000;reset(io);return false;}
        if (!received && (io.read(I2C,0x60)&15)) {word=io.read(I2C,0x54);received=true;}
        if (received && (status&0x80)) {
            io.write(I2C,0x68,status);
            for (unsigned i=0;i<count;++i) bytes[i]=(word>>(8*i))&255;
            return true;
        }
        io.delayUS(10);
    }
    reset(io);return false;
}
template<class IO> bool writePacketRegister(IO &io,unsigned slave,uint8_t reg,uint16_t value) {
    if (slave>127) return false;
    acknowledgeStatus(io);io.write(I2C,0x5c,3);
    unsigned budget=1000;
    while ((io.read(I2C,0x5c)&3) && budget) {--budget;io.delayUS(10);}
    if (!budget || ((io.read(I2C,0x60)>>4)&15)<4) {reset(io);return false;}
    io.write(I2C,0x50,0x10010);io.write(I2C,0x50,2);
    io.write(I2C,0x50,(slave<<1));
    io.write(I2C,0x50,reg|((value>>8)<<8)|((value&255)<<16));
    for (budget=1000;budget;--budget) {
        uint32_t status=io.read(I2C,0x68);
        if (status&0x3c) {reset(io);return false;}
        if (status&0x80) {io.write(I2C,0x68,status);return true;}
        io.delayUS(10);
    }
    reset(io);return false;
}
// Callers hold the shared I2C5 lock. Switch only after a real GPIO transfer
// succeeds; the mode is shared across the battery and audio instances.
inline bool &gpioTransport() {static bool selected=false;return selected;}
template<class IO> bool readRegister(IO &io,unsigned slave,uint8_t reg,uint8_t *bytes,unsigned count,uint32_t *error=0) {
    if (error) *error=0;
    if (gpioTransport()) return NexusI2CGPIO::readRegister(io,slave,reg,bytes,count);
    if (readPacketRegister(io,slave,reg,bytes,count,error)) return true;
    if (!NexusI2CGPIO::readRegister(io,slave,reg,bytes,count)) return false;
    gpioTransport()=true;if (error) *error=0;return true;
}
template<class IO> bool writeRegister(IO &io,unsigned slave,uint8_t reg,uint16_t value) {
    if (gpioTransport()) return NexusI2CGPIO::writeRegister(io,slave,reg,value);
    if (writePacketRegister(io,slave,reg,value)) return true;
    if (!NexusI2CGPIO::writeRegister(io,slave,reg,value)) return false;
    gpioTransport()=true;return true;
}
template<class IO> bool writeBytePacketRegister(IO &io,unsigned slave,uint8_t reg,uint8_t value) {
    if(slave>127)return false;
    acknowledgeStatus(io);io.write(I2C,0x5c,3);
    unsigned budget=1000;
    while((io.read(I2C,0x5c)&3) && budget) {--budget;io.delayUS(10);}
    if(!budget || ((io.read(I2C,0x60)>>4)&15)<4) {reset(io);return false;}
    io.write(I2C,0x50,0x10010);io.write(I2C,0x50,1); // two bytes: register + value
    io.write(I2C,0x50,slave<<1);io.write(I2C,0x50,reg|(uint32_t(value)<<8));
    for(budget=1000;budget;--budget) {
        uint32_t status=io.read(I2C,0x68);
        if(status&0x3c) {reset(io);return false;}
        if(status&0x80) {io.write(I2C,0x68,status);return true;}
        io.delayUS(10);
    }
    reset(io);return false;
}
template<class IO> bool writeByteRegister(IO &io,unsigned slave,uint8_t reg,uint8_t value) {
    // A failed write has an ambiguous commit point. Do not replay a voltage
    // or shutdown command on another transport after a missing ACK.
    return gpioTransport()?NexusI2CGPIO::writeByteRegister(io,slave,reg,value):
        writeBytePacketRegister(io,slave,reg,value);
}

}
#endif
