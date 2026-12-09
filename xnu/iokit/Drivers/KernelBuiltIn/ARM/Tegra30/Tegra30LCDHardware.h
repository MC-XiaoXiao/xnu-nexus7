/* SPDX-License-Identifier: BSD-2-Clause
 * DC word indices; independent of IOSurface, host1x commands and GPU drivers.
 */
#ifndef TEGRA30_LCD_HARDWARE_H
#define TEGRA30_LCD_HARDWARE_H
#include "../LCD/LCDMode.h"
namespace TegraLCD {
enum { Width=800,Height=1280,IRQ=105,
    Command=0x032,Status=0x037,Mask=0x038,Enable=0x039,Access=0x040,Header=0x042,
    SyncWidth=0x407,BackPorch=0x408,Active=0x409,FrontPorch=0x40a,
    Options=0x700,Swap=0x701,Depth=0x703,Position=0x704,Size=0x705,
    Prescaled=0x706,DDA=0x709,Stride=0x70a,AddressMode=0x70d,
    Base=0x800,HOffset=0x806,VOffset=0x808,VBlank=1U<<2 };
inline bool reservation(uint32_t base,uint32_t row,uint32_t width,uint32_t height,
                        uint32_t depth,uint32_t ramBase,uint32_t ramBytes,
                        uint32_t reservedBase,uint32_t reservedBytes,bool managedReservation=false) {
    uint64_t bytes=(uint64_t)row*height,end=(uint64_t)base+bytes;
    return ramBase==0x80000000U && ramBytes && ramBytes<=0x40000000U &&
        base>=ramBase && !(base&4095) && width==Width && height==Height && depth==16 &&
        row>=Width*2 && !(row&3) && row<=16384 && end<=0xc0000000ULL &&
        ((uint64_t)base>=(uint64_t)ramBase+ramBytes || managedReservation) &&
        reservedBase==base && reservedBytes==bytes;
}
inline bool window(uint32_t options,uint32_t h,uint32_t v,uint32_t dda,unsigned element=2) {
    const uint32_t allowed=(1U<<30)|(1U<<6)|5;
    const uint32_t ubootDDA=(Height*0x1000U/(Height-1))<<16|Width*0x1000U/(Width-1);
    if(!(options&(1U<<30)) || (options&~allowed) ||
       (dda!=0x10001000U && dda!=ubootDDA))return false;
    if((options&5)==5)return h==Width*element-1 && v==Height-1;
    return !(options&5) && !h && !v;
}
template<class Registers> bool readMode(Registers &r,uint32_t base,uint32_t row,LCD::Mode &m,uint32_t depth=16) {
    if(depth!=16 && depth!=32)return false;
    const unsigned element=depth/8;
    uint32_t access=r.read(Access),header=r.read(Header);
    r.write(Access,access|1U);r.write(Header,1U<<4);
    bool ok=(r.read(Command)&0x60)==0x20 && r.read(Active)==(Height<<16|Width) &&
        window(r.read(Options),r.read(HOffset),r.read(VOffset),r.read(DDA),element) &&
        r.read(Depth)==(depth==16?6U:12U) && !r.read(Swap) && r.read(Base)==base &&
        !r.read(Position) && r.read(Size)==(Height<<16|Width) &&
        r.read(Prescaled)==(Height<<16|Width*element) && (r.read(Stride)&0xffff)==row &&
        !r.read(AddressMode) && !r.read(0x707) && !r.read(0x708);
    uint32_t sync=r.read(SyncWidth),back=r.read(BackPorch),front=r.read(FrontPorch);
    for(unsigned i=1;ok && i<3;++i) {
        r.write(Header,1U<<(4+i));ok=!(r.read(Options)&(1U<<30));
    }
    r.write(Header,header);r.write(Access,access);
    LCD::Mode mode={Width,Height,row,depth,sync&0xffff,sync>>16,
        back&0xffff,back>>16,front&0xffff,front>>16,0};
    if(!ok || !LCD::validMode(mode))return false;
    m=mode;return true;
}
// DC window format facts: B5G6R5=6, B8G8R8A8=12. Keep format,
// byte stride and reverse-fetch offsets in one shadow-bank transaction.
template<class Registers> bool programWindow(Registers &r,uint32_t base,uint32_t row,uint32_t depth,bool reverse) {
    if((depth!=16 && depth!=32) || (base&4095) || (row&3) || row<Width*(depth/8) || row>16384)return false;
    const unsigned element=depth/8;
    r.write(Depth,depth==16?6:12);r.write(Swap,0);r.write(0x702,0);r.write(Position,0);
    r.write(Size,(Height<<16)|Width);r.write(Prescaled,(Height<<16)|(Width*element));
    r.write(0x707,0);r.write(0x708,0);r.write(DDA,0x10001000);
    r.write(Stride,row);r.write(0x70b,0);r.write(AddressMode,0);
    r.write(Base,base);r.write(HOffset,reverse?Width*element-1:0);r.write(VOffset,reverse?Height-1:0);
    r.write(0x70f,0xff00);r.write(0x710,0xff00);
    r.write(Options,(1U<<30)|(depth==16?(1U<<6):0)|(reverse?5:0));
    return true;
}
template<class Registers> bool activeWindow(Registers &r,uint32_t base,uint32_t row,uint32_t depth) {
    const uint32_t access=r.read(Access);r.write(Access,1);
    const bool active=r.read(Base)==base && r.read(Stride)==row && r.read(Depth)==(depth==16?6U:12U);
    r.write(Access,access);return active;
}
template<class Registers> bool runningWindow(Registers &r,uint32_t base,uint32_t row,uint32_t depth) {
    const uint32_t access=r.read(Access);r.write(Access,1);
    const bool active=(r.read(Command)&0x60)==0x20 && r.read(Base)==base &&
        r.read(Stride)==row && r.read(Depth)==(depth==16?6U:12U);
    r.write(Access,access);return active;
}
// The caller masks the controller IRQ and excludes its CPU-side filter.
// A changed active window proves a real latch even if its edge arrived
// between ACT_REQ and this wait. Unchanged windows still wait for a new edge.
template<class Registers> bool prepareScanBoundary(Registers &r,uint32_t base,uint32_t row,
                                                  uint32_t depth,bool changed,unsigned cpus,bool &notify) {
    notify=false;
    bool scanning=false;
    // Local IRQ exclusion serializes the controller filter only when no
    // secondary CPU can run it. Other boot configurations retain the wait.
    const bool trackChange=changed && cpus==1;
    if(trackChange) {
        const uint32_t access=r.read(Access);r.write(Access,1);
        scanning=(r.read(Command)&0x60)==0x20;r.write(Access,access);
    }
    // A stopped controller can update its active bank without a scan edge.
    const bool trackLatch=trackChange && scanning;
    if(trackLatch && activeWindow(r,base,row,depth)) {
        if(r.read(Status)&VBlank){r.write(Status,VBlank);notify=true;}
        return true;
    }
    r.write(Status,VBlank);
    // Catch a latch racing the stale-status clear. The first active-bank
    // check proved it had not happened yet, so this edge was not delivered.
    if(trackLatch && activeWindow(r,base,row,depth)) {
        r.write(Status,VBlank);notify=true;return true;
    }
    return false;
}
// Confirm the active bank at the first boundary. A shadow update which
// missed that boundary may need one more; never retire the old scanout until
// base, stride and format all match the requested active window.
enum Activation { InvalidWindow,WaitFailed,NotLatched,WindowLatched };
template<class Registers> Activation activateWindow(Registers &r,uint32_t base,uint32_t row,
                                                   uint32_t depth,bool reverse,uint32_t &error) {
    const uint32_t access=r.read(Access),header=r.read(Header);error=0;
    r.write(Access,0);r.write(Header,16);
    if(!programWindow(r,base,row,depth,reverse)) {
        r.write(Header,header);r.write(Access,access);return InvalidWindow;
    }
    const bool changed=!activeWindow(r,base,row,depth);
    r.write(0x41,0x200);r.write(0x41,2);
    bool active=false;
    for(unsigned boundary=0;boundary<2;++boundary) {
        error=r.waitScanBoundary(base,row,depth,changed);if(error)break;
        active=activeWindow(r,base,row,depth);
        if(active)break;
    }
    r.write(Header,header);r.write(Access,access);
    return error?WaitFailed:active?WindowLatched:NotLatched;
}
template<class Registers> bool programMode(Registers &r,const LCD::Mode &m,uint32_t base,
                                          unsigned divider,bool reverse) {
    if(!LCD::validMode(m) || m.width!=Width || m.height!=Height ||
       !m.hFrontPorch || !m.vFrontPorch || divider>255 || (base&4095))return false;
    r.write(Access,0); // program assembly, never modify a live active window
    r.write(Command,0);r.write(Mask,0);r.write(Enable,0);
    r.write(Status,0xffffffffU);r.write(0x03a,0);r.write(0x03b,0);
    r.write(0x406,0x00010001); // REF_TO_SYNC
    r.write(SyncWidth,(m.vSync<<16)|m.hSync);
    r.write(BackPorch,(m.vBackPorch<<16)|m.hBackPorch);
    // DC timing fields are counts, as in NVIDIA's Grouper DC driver. The
    // independent REF_TO_SYNC register does not add to the frame total.
    r.write(FrontPorch,(m.vFrontPorch<<16)|m.hFrontPorch);
    r.write(Active,(m.height<<16)|m.width);
    r.write(0x400,0);r.write(0x401,0);r.write(0x402,0);r.write(0x403,0x20);r.write(0x404,1);
    r.write(0x405,0);
    r.write(0x42e,divider);r.write(0x42f,0); // DF1P1C, MSB, red/blue order
    r.write(0x430,0);r.write(0x431,0x00010001);r.write(0x432,5);
    r.write(0x435,0); // black border
    const uint32_t select[7]={0,0,0,0,0x00210222,0x00002200,0x00020000};
    for(unsigned i=0;i<4;++i) {
        r.write(0x302+i,0);r.write(0x306+i,i==1?0x01000000:0);r.write(0x30a+i,0);
    }
    for(unsigned i=0;i<7;++i)r.write(0x314+i,select[i]);
    for(unsigned i=1;i<3;++i) {r.write(Header,1U<<(4+i));r.write(Options,0);}
    r.write(Header,1U<<4);
    if(!programWindow(r,base,m.rowBytes,m.depth,reverse))return false;
    r.write(0x036,0x00050155); // RGB output power pins
    r.write(0x041,0xf00);r.write(0x041,0xf); // general and windows A/B/C update/activate
    return true;
}
template<class Registers> bool setScanning(Registers &r,bool on) {
    r.write(Access,0);r.write(Command,on?0x20:0);
    r.write(0x041,0x100);r.write(0x041,1);
    for(unsigned i=0;i<100;++i) {
        r.write(Access,1);
        bool done=(r.read(Command)&0x60)==(on?0x20U:0U);
        r.write(Access,0);
        if(done)return true;
        r.delayMS(1);
    }
    return false;
}
}
#endif
