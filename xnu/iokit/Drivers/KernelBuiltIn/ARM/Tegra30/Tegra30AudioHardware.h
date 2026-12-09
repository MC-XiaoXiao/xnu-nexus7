/* SPDX-License-Identifier: BSD-2-Clause
 * Grouper I2S1 / APBIF0 / RT5640. Register definitions independently encoded
 * from the Tegra30 and RT5640 interfaces; no Linux runtime dependencies.
 */
#ifndef TEGRA30_AUDIO_HARDWARE_H
#define TEGRA30_AUDIO_HARDWARE_H
#include "Tegra30I2CPacket.h"
namespace NexusAudioHW {
enum {I2C=0,CAR=1,GPIO=2,Pinmux=3,Audio=4,DMA=5,PMC=6,BankCount=7,
      RingBytes=32768,HalfFrames=4096,OutputChannel=14,InputChannel=15};
enum {ClockOutControl=0x1a8,Clock1Mask=(3U<<6)|(1U<<2),
      Clock1Extern1=(3U<<6)|(1U<<2)};
enum {ConfiglinkResetL=(1U<<30)|(1U<<18)|(1U<<11)|(1U<<10),
      ConfiglinkResetV=(1U<<5)|(1U<<6)|(1U<<10)|(1U<<11)|(1U<<12)|(1U<<13)|(1U<<14)};
inline unsigned channel(unsigned n) {return 0x1000+n*32;}
template<class IO> bool codec(IO &io,unsigned reg,uint16_t value) {
    return NexusI2C5::writeRegister(io,0x1c,reg,value);
}
template<class IO> bool codecRead(IO &io,unsigned reg,uint16_t &value) {
    uint8_t bytes[2];if (!NexusI2C5::readRegister(io,0x1c,reg,bytes,2)) return false;
    value=(unsigned(bytes[0])<<8)|bytes[1];return true;
}
template<class IO> bool classD(IO &io,bool on) {
    // CLSD_INT_REG1 uses only bits 15:12 for speaker gating. The board
    // reference updates this mask; do not destroy the remaining private bits.
    uint16_t value;
    return codec(io,0x6a,0x1c) && codecRead(io,0x6c,value) &&
        codec(io,0x6c,uint16_t((value&0x0fff)|(on?0xf000:0)));
}
template<class IO> bool wait(IO &io,unsigned bank,unsigned reg,uint32_t mask,uint32_t value,unsigned count) {
    while (count--) {if ((io.read(bank,reg)&mask)==value) return true;io.delayUS(10);}return false;
}
template<class IO> void gpio(IO &io,unsigned n,bool value) {
    NexusGPIO::output(io,n,value);
}
template<class IO> void stop(IO &io) {
    // Mute while the codec still has its serial clock, before tearing down
    // the stream. The reverse order exposes the last sample/clock transient.
    codec(io,1,0xc8c8);codec(io,2,0xc8c8);
    classD(io,false);
    // Disable requests before detaching DMA memory; retain MCLK for controls.
    io.write(Audio,0x400,3);io.write(Audio,0,0x00070777);
    io.write(DMA,channel(OutputChannel),0);io.write(DMA,channel(InputChannel),0);
    codec(io,0x61,0);codec(io,0x62,0);codec(io,0x65,0);codec(io,0x66,0);
    gpio(io,83,false);gpio(io,84,true);
}
template<class IO> bool clocks(IO &io) {
    if (!NexusI2C5::prepare(io)) return false;
    // Do not change PLL_P/out1, which is shared with the rest of the board.
    uint32_t out=io.read(CAR,0xa4)&0xffff;
    if ((out&3)!=3) return false;
    uint64_t parent=816000000ULL/(((out>>8)&255)+2);
    unsigned n,m,div,cp;
    if (parent==9600000) {n=288;m=5;div=88;cp=4;}
    else return false;
    io.write(CAR,0xb0,(n<<8)|m);
    io.write(CAR,0xbc,(io.read(CAR,0xbc)&~0xf00U)|(cp<<8)|(1U<<18));
    io.write(CAR,0xb0,(1U<<30)|(n<<8)|m);
    if (!wait(io,CAR,0xb0,1U<<27,1U<<27,1000)) return false;
    io.write(CAR,0xb4,((div<<8)|3)); // 12.288 MHz
    io.write(CAR,0x100,14); // I2S1 = MCLK/8 = 1.536 MHz, 32 bits/frame
    io.write(CAR,0x3ec,0); // EXTERN1 = PLL_A_OUT0
    io.write(CAR,0x3d0,3U<<30); // AHUB from crystal, no shared PLL changes
    io.write(CAR,0x320,1U<<11);io.write(CAR,0x328,1U<<2);
    io.write(CAR,0x440,(1U<<10)|(1U<<11)|(1U<<24)); // V: AHUB/APBIF/EXTERN1
    // Configlink traverses every audio module: a reset slave stalls the bus,
    // even when that slave's serial audio path is unused.
    io.write(CAR,0x300,ConfiglinkResetL);io.write(CAR,0x308,1U<<2);
    io.write(CAR,0x430,ConfiglinkResetV|(1U<<24));io.delayUS(10);
    io.write(CAR,0x304,ConfiglinkResetL);io.write(CAR,0x30c,1U<<2);
    io.write(CAR,0x434,ConfiglinkResetV|(1U<<24));io.delayUS(10);
    for (unsigned pad=214;pad<=217;++pad)
        io.write(Pinmux,pad*4,(io.read(Pinmux,pad*4)&~0x7fU)|0x20);
    io.write(Pinmux,211*4,io.read(Pinmux,211*4)&~0x7fU);
    for (unsigned pin=2;pin<=5;++pin) NexusGPIO::function(io,pin,false);
    NexusGPIO::function(io,180,false); // CLK1_OUT PW4 SFIO
    // CAR EXTERN1 does not drive the pin directly. PMC selects its parent
    // (3 = EXTERN1) at bits 7:6 and gates CLK1_OUT at bit 2. Preserve CLK2/3.
    io.write(PMC,ClockOutControl,(io.read(PMC,ClockOutControl)&~Clock1Mask)|Clock1Extern1);
    if ((io.read(PMC,ClockOutControl)&Clock1Mask)!=Clock1Extern1) return false;
    gpio(io,83,false);gpio(io,84,true);
    return true;
}
template<class IO> bool prepare(IO &io) {
    if (!clocks(io)) return false;
    uint16_t id;
    if (!codecRead(io,0xff,id) || id!=0x6231) return false;
    if (!codec(io,0,0)) return false;
    io.delayUS(10000);
    // Internal speaker + analog IN2 microphone; headphone output stays muted.
    const uint16_t config[][2]={
        {1,0xc8c8},{2,0xc8c8},{0x63,0xa810},
        {0x70,0x8000},{0x73,0x0114},{0x80,0},
        {0x2a,0x1414},{0x46,0x0036},{0x47,0x0036},
        {0x48,0xe800},{0x49,0x2800},{0x0e,0x0840},
        {0x3c,0x006f},{0x3e,0x006f},{0x27,0x1000},
        {0x93,0x3030},{0x8d,0xa000},
        {0x6a,0x3d},{0x6c,0x2600},{0x6a,0x12},{0x6c,0x0aa8},
        {0x6a,0x14},{0x6c,0x8aaa},{0x6a,0x23},{0x6c,0x0804}};
    for (unsigned i=0;i<sizeof(config)/sizeof(config[0]);++i)
        if (!codec(io,config[i][0],config[i][1])) return false;
    io.delayUS(100000);if (!codec(io,0x63,0xe818)) return false;
    // Stereo 16-bit packed APBIF0, I2S1 master, I2S one-bit offset.
    io.write(Audio,0,0x00070777);io.write(Audio,0x14,0x01013300);io.write(Audio,0x18,0x01013304);
    io.write(Audio,0x214,1); // I2S1 RX <- APBIF0 TX
    io.write(Audio,0x200,1U<<5); // APBIF0 RX <- I2S1 TX
    io.write(Audio,0x400,0x403);io.write(Audio,0x404,15);io.write(Audio,0x408,0x10001);
    io.write(Audio,0x40c,0);io.write(Audio,0x410,0x101); // slot 0 in both LRCK directions
    io.write(Audio,0x414,0x01013304);io.write(Audio,0x418,0x01013300);
    return true;
}
inline bool validDMA(uint64_t address,unsigned length) {
    return address && !(address&4095) && length>=RingBytes && address<=0xffffffffULL-RingBytes+1;
}
template<class IO> bool start(IO &io,uint64_t out,unsigned outLength,uint64_t in,unsigned inLength,
    uint16_t outputLevel=0x0a0a,uint16_t inputLevel=0x2f2f,uint16_t digitalLevel=0xafaf,bool digitalMute=false) {
    if (!validDMA(out,outLength) || !validDMA(in,inLength)) return false;
    if ((io.read(PMC,ClockOutControl)&Clock1Mask)!=Clock1Extern1) return false;
    // Channels 14/15 are explicitly assigned to this service. Never take a live channel.
    if ((io.read(DMA,channel(OutputChannel))|io.read(DMA,channel(InputChannel)))&(1U<<31)) return false;
    if (!codec(io,1,uint16_t(outputLevel|0x8080)) ||
        !codec(io,0x64,0x4400) || !codec(io,0x65,0x3c00) || !codec(io,0x66,0xc000) ||
        !codec(io,0x61,0x9806) || !codec(io,0x62,0x8000)) return false;
    gpio(io,83,true);gpio(io,84,true); // board PK3 internal mic, PK4 external mic
    // Settle the powered mixers before enabling class-D. Keep the speaker
    // muted until I2S is clocking; only the final unmute runs after DMA starts.
    io.delayUS(1000);
    if (!codec(io,0x61,0x9807) || !classD(io,true) ||
        !codec(io,0x1c,inputLevel) || !codec(io,0x19,digitalLevel) ||
        !codec(io,0x2a,uint16_t(0x1414|(digitalMute?0x4040:0)))) return false;
    io.write(DMA,0x0,io.read(DMA,0x0)|(1U<<31)); // APB_DMA_GEN.ENB
    // Latch per-channel EOC status, while keeping these polled IRQs masked.
    io.write(DMA,0x1c,io.read(DMA,0x1c)&~((1U<<OutputChannel)|(1U<<InputChannel)));
    for (unsigned i=0;i<2;++i) {
        unsigned base=channel(i?InputChannel:OutputChannel);
        io.write(DMA,base+4,1U<<30);
        io.write(DMA,base+0x10,i?uint32_t(in):uint32_t(out));
        io.write(DMA,base+0x14,(1U<<31)|(2U<<28)|(5U<<24)|(1U<<19)); // AHB_SEQ interrupt generation for ping/pong EOC
        io.write(DMA,base+0x18,i?0x70080010:0x7008000c);
        io.write(DMA,base+0x1c,(2U<<28)|(1U<<16));
        io.write(DMA,base,(1U<<31)|(1U<<30)|(1U<<21)|(1U<<16)|((RingBytes/8-1)<<2)|(i?0:1U<<28));
    }
    io.write(Audio,0,0xc0070777);io.write(Audio,0x400,0xc0000403);
    if (!codec(io,1,outputLevel)) {stop(io);return false;}
    return true;
}
// Only actual DMA status advances the HAL timestamp; a timer never invents samples.
template<class IO> bool completion(IO &io,unsigned n,uint32_t &status) {
    status=io.read(DMA,channel(n)+4);
    if (!(status&(1U<<30))) return false;
    io.write(DMA,channel(n)+4,1U<<30);return true;
}
}
#endif
