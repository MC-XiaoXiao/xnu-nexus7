/* SPDX-License-Identifier: BSD-2-Clause
 * Tegra30 LCD hardware lifetime and Nexus7 panel binding. Apple-style controller
 * and panel power are sequenced by IOLCDController, independent of GPU services.
 */
#include "../LCD/IOLCDController.h"
#include "../LCD/LCDScanoutMemory.h"
#include "Tegra30LCDHardware.h"
#if TEGRA30_LCD_IRQ_WAIT
#include "Tegra30LCDIRQWait.h"
#endif
#include "Nexus7LCDPanel.h"
#if defined(TEGRA30_POWER)
#include "Tegra30Clock.h"
#endif
#include "../AppleARMPlatform/AppleARMIO.h"
#include <IOKit/IOLib.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <libkern/c++/OSData.h>
#include <kern/clock.h>
#include <mach/mach_time.h>
#include <arm/boot_memory.h>
#include <arm/machine_routines.h>
#if TEGRA30_PROFILE
#include <sys/sysctl.h>
static unsigned lcdAlreadyLatched;
SYSCTL_UINT(_debug, OID_AUTO, tegra_lcd_already_latched, CTLFLAG_RD | CTLFLAG_LOCKED,
    &lcdAlreadyLatched, 0, "Changed scanout latched before its boundary wait");
#endif
extern "C" {
#include <pexpert/pexpert.h>
#include <pexpert/boot.h>
}
namespace {
struct ScanoutSegments {
    IOMemoryDescriptor &memory;
    explicit ScanoutSegments(IOMemoryDescriptor &m):memory(m) {}
    uint64_t segment(uint32_t offset,uint32_t &length) {
        IOByteCount count=0;
        uint64_t address=memory.getPhysicalSegment(offset,&count,kIOMemoryMapperNone);
        length=(uint32_t)count;
        return address;
    }
};
}
class Tegra30LCD : public IOLCDController {
    OSDeclareDefaultStructors(Tegra30LCD)
    IOMemoryMap *maps[TegraLCD::BankCount],*scanoutMap;
    volatile uint32_t *banks[TegraLCD::BankCount];
    IOMemoryDescriptor *scanoutMemory;
    IOBufferMemoryDescriptor *presentationMemory[2];
    void *presentationCPU[2];
    uint32_t presentationBase[2];
    bool presentationPrepared[2];
    LCD::ScanoutLease<IOBufferMemoryDescriptor,IODirection> directScanout;
    uint32_t directBase;
    bool directNeedsCPURefresh;
#if TEGRA30_LCD_IRQ_WAIT
    volatile uint32_t irqSequence;
    uint64_t irqWaits,irqWaitTimeouts;
#if TEGRA30_PROFILE
    volatile uint64_t irqRecentTicks[8];
#endif
#endif
    volatile void *scanoutCPU;
    TegraLCD::ClockState clocks;
#if defined(TEGRA30_POWER)
    Tegra30Clock *clockController;
    bool clockClaimed;
#endif
    Nexus7LCD::Panel panel;
    uint32_t base,bootBase,row,bytes,savedMask,savedEnable;
    uint32_t activeRow,activeDepth,presentationRow,presentationBytes;
    uint64_t presentedFrames,directFrames,copyTicks,latchTicks;
    bool configured,ownsController,ownBuffer,prepared,clearScanout,reverse;
    bool createScanout(boot_args *,uint32_t,uint32_t);
    bool createPresentation();
    IOReturn activateScanout(uint32_t,uint32_t,uint32_t);
    IOReturn wait_scan_boundary(uint32_t,uint32_t,uint32_t,bool);
    uint32_t measuredPixelClock();
    void publishTimings();
    bool preparePWM();
    bool switchClocks(bool);
public:
    uint32_t readBank(unsigned bank,unsigned offset) {
        OSSynchronizeIO();return banks[bank][offset/4];
    }
    void writeBank(unsigned bank,unsigned offset,uint32_t value) {
        banks[bank][offset/4]=value;OSSynchronizeIO();
    }
    uint32_t read(unsigned word) {return readBank(TegraLCD::DC,word*4);}
    void write(unsigned word,uint32_t value) {writeBank(TegraLCD::DC,word*4,value);}
    void delayMS(unsigned value) {IOSleep(value);}
    uint32_t waitScanBoundary(uint32_t address,uint32_t stride,uint32_t depth,bool changed) {
        return (uint32_t)wait_scan_boundary(address,stride,depth,changed);
    }
    void delayUS(unsigned value) {IODelay(value);}
    virtual bool init(OSDictionary * = 0);
    virtual IOService *probe(IOService *,SInt32 *);
protected:
    virtual bool start_hardware(IOService *);
    virtual void joinPowerTree(IOService *);
    virtual void stop_hardware(IOService *);
    virtual bool acknowledge_vblank();
    virtual void enable_controller_interrupts(bool);
    virtual IOReturn program_hardware(const LCD::Mode &);
    virtual IOReturn set_controller_power(bool);
    virtual IOReturn initialize_controller();
    virtual IOReturn set_panel_power(bool);
    virtual IOReturn set_scanout(bool);
    virtual IOReturn wait_vblank();
    virtual bool presentationUsesVBlankIRQ() const;
    virtual IOReturn update_backlight(uint32_t);
    virtual IOReturn paint_test_pattern();
    virtual IOReturn finish_test_pattern();
    virtual IOReturn present_pixels(const LCD::Pixels &,IOBufferMemoryDescriptor *,bool);
    virtual bool retains_scanout_memory(IOBufferMemoryDescriptor *memory) const {return directScanout.contains(memory);}
    virtual bool preserved_presentation();
    virtual IOReturn restore_boot_console();
    virtual IOReturn copy_scanout(void *,uint32_t,LCD::CaptureInfo &);
};
OSDefineMetaClassAndStructors(Tegra30LCD,IOLCDController)
bool Tegra30LCD::init(OSDictionary *p) {
    bzero(maps,sizeof(maps));bzero(banks,sizeof(banks));
    scanoutMap=0;scanoutMemory=0;scanoutCPU=0;base=bootBase=row=bytes=savedMask=savedEnable=0;
    activeRow=activeDepth=presentationRow=presentationBytes=0;
    presentedFrames=directFrames=copyTicks=latchTicks=0;directBase=0;directNeedsCPURefresh=false;
#if TEGRA30_LCD_IRQ_WAIT
    irqSequence=0;irqWaits=irqWaitTimeouts=0;
#if TEGRA30_PROFILE
    bzero((void *)irqRecentTicks,sizeof(irqRecentTicks));
#endif
#endif
    bzero(presentationMemory,sizeof(presentationMemory));bzero(presentationCPU,sizeof(presentationCPU));
    bzero(presentationBase,sizeof(presentationBase));bzero(presentationPrepared,sizeof(presentationPrepared));
    configured=ownsController=ownBuffer=prepared=clearScanout=false;reverse=true;
    clocks.reset();panel.reset();
#if defined(TEGRA30_POWER)
    clockController=0;clockClaimed=false;
#endif
    return IOLCDController::init(p);
}
IOService *Tegra30LCD::probe(IOService *p,SInt32 *score) {
    int enabled=1,legacy=0;
    PE_parse_boot_argn("nexus7_lcd",&enabled,sizeof(enabled));
    PE_parse_boot_argn("nexus7_display",&legacy,sizeof(legacy));
    if(enabled!=1)return 0;
    if(legacy==1) {IOLog("[tegra-lcd] refusing simultaneous legacy framebuffer owner\n");return 0;}
    return IOLCDController::probe(p,score);
}
bool Tegra30LCD::createScanout(boot_args *args,uint32_t reservedBase,uint32_t reservedBytes) {
    if(args->Video.v_baseAddr) {
        base=args->Video.v_baseAddr;row=args->Video.v_rowBytes;
        if(!TegraLCD::reservation(base,row,args->Video.v_width,args->Video.v_height,
            args->Video.v_depth,args->physBase,args->memSize,reservedBase,reservedBytes,
            arm_boot_memory_reserved_range(base,row*args->Video.v_height)))return false;
    } else if(reservedBase || reservedBytes) {
        base=reservedBase;row=nativeMode.rowBytes;
        if(!TegraLCD::reservation(base,row,TegraLCD::Width,TegraLCD::Height,16,
            args->physBase,args->memSize,reservedBase,reservedBytes,
            arm_boot_memory_reserved_range(base,row*TegraLCD::Height)))return false;
    } else {
        if(initiallyPowered)return false; // never replace unknown live scanout
        row=nativeMode.rowBytes;
    }
    bootBase=base;bytes=row*TegraLCD::Height;
    if(!base || diagnosticRequested) {
        // The boot console retains its reserved memory. Diagnostic pixels must
        // never race its glyph rendering or pixel-copy scrolling.
        IOBufferMemoryDescriptor *buffer=IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
            kernel_task,kIODirectionOut|kIOMemoryPhysicallyContiguous|kIOMemoryMapperNone|
            kIOMapInhibitCache,bytes,0xfffff000ULL);
        if(!buffer) {IOLog("[tegra-lcd] contiguous allocation failed bytes=%u\n",bytes);return false;}
        scanoutMemory=buffer;ownBuffer=true;
        IOReturn ready=buffer->prepare(kIODirectionOut);
        if(ready) {IOLog("[tegra-lcd] buffer prepare failed %x\n",ready);return false;}
        prepared=true;
        // getPhysicalSegment stops at a UPL boundary even when the next UPL is
        // physically adjacent. Check every segment, not just the first one.
        ScanoutSegments segments(*buffer);
        if(!LCD::contiguousScanout(segments,bytes,args->physBase,args->memSize,base)) {
            IOLog("[tegra-lcd] buffer physical continuity failed bytes=%u RAM=%x+%x\n",
                bytes,args->physBase,args->memSize);return false;
        }
        // The descriptor already owns the uncached kernel mapping. A second
        // map is unnecessary and can change the virtual-range cache contract.
        scanoutCPU=buffer->getBytesNoCopy();
        if(!scanoutCPU) {IOLog("[tegra-lcd] buffer has no kernel mapping\n");return false;}
    }
    nativeMode.rowBytes=row;
    if(!scanoutMemory) {
        IOPhysicalRange range={base,bytes};
        scanoutMemory=IOMemoryDescriptor::withOptions(&range,1,0,0,
            kIOMemoryTypePhysical|kIODirectionOut|kIOMemoryMapperNone);
        if(!scanoutMemory || scanoutMemory->prepare(kIODirectionOut)!=kIOReturnSuccess)return false;
        prepared=true;
    }
    if(ownBuffer)return scanoutCPU!=0;
    scanoutMap=scanoutMemory->map(kIOMapInhibitCache);
    if(!scanoutMap || scanoutMap->getLength()<bytes || !scanoutMap->getAddress())return false;
    scanoutCPU=(volatile void *)scanoutMap->getAddress();return true;
}
uint32_t Tegra30LCD::measuredPixelClock() {
    if((readBank(TegraLCD::CAR,0x138)>>29)!=2)return 0;
    uint32_t pll=readBank(TegraLCD::CAR,0xd0);
    if(!(pll&TegraLCD::PLLLock))return 0;
    uint32_t rate=TegraLCD::pllRate(pll,TegraLCD::pllReference(*this));
    uint32_t control=read(0x42e);
    return !(control&0xf00)?rate/((control&255)+2):0;
}
void Tegra30LCD::publishTimings() {
    const uint64_t horizontal=(uint64_t)nativeMode.width+nativeMode.hSync+
        nativeMode.hBackPorch+nativeMode.hFrontPorch;
    const uint64_t vertical=(uint64_t)nativeMode.height+nativeMode.vSync+
        nativeMode.vBackPorch+nativeMode.vFrontPorch;
    setProperty("LCDPixelClockHz",nativeMode.pixelClockHz,32);
    setProperty("LCDHorizontalTotal",horizontal,32);setProperty("LCDVerticalTotal",vertical,32);
    setProperty("LCDHFrontPorch",nativeMode.hFrontPorch,32);setProperty("LCDVFrontPorch",nativeMode.vFrontPorch,32);
    if(nativeMode.pixelClockHz)setProperty("LCDFrameIntervalNS",
        (horizontal*vertical*1000000000ULL+nativeMode.pixelClockHz/2)/nativeMode.pixelClockHz,64);
}
bool Tegra30LCD::start_hardware(IOService *p) {
    if(!OSDynamicCast(AppleARMIODevice,p))return false;
    OSData *profile=OSDynamicCast(OSData,p->getProperty("LCDPanelProfile"));
    const char expected[]="asus,grouper-lvds";
    if(!profile || profile->getLength()!=sizeof(expected) ||
       memcmp(profile->getBytesNoCopy(),expected,sizeof(expected)))return false;
    OSData *mode=OSDynamicCast(OSData,p->getProperty("LCDNativeMode"));
    if(!mode || mode->getLength()!=sizeof(nativeMode))return false;
    memcpy(&nativeMode,mode->getBytesNoCopy(),sizeof(nativeMode));
    if(!LCD::validMode(nativeMode) || nativeMode.width!=TegraLCD::Width ||
       nativeMode.height!=TegraLCD::Height || nativeMode.depth!=16 ||
       nativeMode.pixelClockHz!=68000000)return false;
    const uint32_t physical[5]={0x54200000,0x60006000,0x6000d000,0x70003000,0x7000a000};
    const uint32_t lengths[5]={0x40000,0x1000,0x1000,0x400,0x1000};
    for(unsigned i=0;i<TegraLCD::BankCount;++i) {
        maps[i]=p->mapDeviceMemoryWithIndex(i,kIOMapInhibitCache);
        if(!maps[i] || maps[i]->getPhysicalAddress()!=physical[i] ||
           maps[i]->getLength()!=lengths[i] || !maps[i]->getAddress())return false;
        banks[i]=(volatile uint32_t *)maps[i]->getAddress();
    }
#if defined(TEGRA30_POWER)
    clockController=Tegra30Clock::copyController();
    if(!clockController || !(clockClaimed=clockController->claimDisplay(this)))return false;
#endif
    clocks.accessible=!(readBank(TegraLCD::CAR,4)&TegraLCD::DisplayClock) &&
        (readBank(TegraLCD::CAR,0x10)&(TegraLCD::DisplayClock|TegraLCD::HostClock))==
        (TegraLCD::DisplayClock|TegraLCD::HostClock);
    if(clocks.accessible) {
        savedMask=read(TegraLCD::Mask);savedEnable=read(TegraLCD::Enable);
        if(savedMask&savedEnable)return false; // an existing interrupt owner
        initiallyPowered=(read(TegraLCD::Command)&0x60)!=0;
    }
    boot_args *args=(boot_args *)PE_state.bootArgs;
    if(!args)return false;
    IORegistryEntry *entry=IORegistryEntry::fromPath("/chosen/memory-map",gIODTPlane);
    OSData *data=entry?OSDynamicCast(OSData,entry->getProperty("Framebuffer")):0;
    uint32_t reserved[2]={0,0};
    if(data && data->getLength()==sizeof(reserved))memcpy(reserved,data->getBytesNoCopy(),sizeof(reserved));
    if(entry)entry->release();
    int cold=0;PE_parse_boot_argn("nexus7_lcd_cold",&cold,sizeof(cold));forceColdStart=cold==1;
    int test=0;PE_parse_boot_argn("nexus7_lcd_test",&test,sizeof(test));diagnosticRequested=test==1;
    if(diagnosticRequested)forceColdStart=true;
    if(!createScanout(args,reserved[0],reserved[1])) {IOLog("[tegra-lcd] scanout allocation/validation failed\n");return false;}
    LCD::Mode coldMode=nativeMode;
    clearScanout=ownBuffer;
    if(initiallyPowered) {
        LCD::Mode bootMode;
        if(!TegraLCD::readMode(*this,bootBase,row,bootMode)) {
            IOLog("[tegra-lcd] boot window mismatch cmd=%x active=%x opt=%x base=%x stride=%x dda=%x\n",
                read(TegraLCD::Command),read(TegraLCD::Active),read(TegraLCD::Options),read(TegraLCD::Base),read(TegraLCD::Stride),read(TegraLCD::DDA));
            return false;
        }
        uint32_t access=read(TegraLCD::Access),header=read(TegraLCD::Header);
        write(TegraLCD::Access,1);write(TegraLCD::Header,16);
        reverse=(read(TegraLCD::Options)&5)==5;
        write(TegraLCD::Header,header);write(TegraLCD::Access,access);
        bootMode.pixelClockHz=measuredPixelClock();
        if(!bootMode.pixelClockHz) {
            // A different boot parent need not be reconstructed: use the board's
            // native timings after a full Off, with the known scanout reserved.
            forceColdStart=true;
            IOLog("[tegra-lcd] boot parent %x requires native cold reconstruction\n",readBank(TegraLCD::CAR,0x138));
        }
        if(!preparePWM() || !panel.prepare(*this,clocks.pwmRate,true)) {
            IOLog("[tegra-lcd] PWM preparation failed rate=%u\n",clocks.pwmRate);return false;
        }
        initialPanelPowered=(readBank(TegraLCD::GPIO,Nexus7LCD::gpioOffset(Nexus7LCD::PanelRail,0x20))&(1U<<(Nexus7LCD::PanelRail%8))) &&
            (readBank(TegraLCD::GPIO,Nexus7LCD::gpioOffset(Nexus7LCD::BridgeEnable,0x20))&(1U<<(Nexus7LCD::BridgeEnable%8)));
        panel.powered=initialPanelPowered;
        nativeMode=bootMode;
        uint32_t pwm=readBank(TegraLCD::PWM,0),ticks=(pwm>>16)&511;
        initialBacklight=(pwm&(1U<<31))?(ticks>=256?65535:ticks*65535/256):0;
        initiallyPowered=true;configured=true;activeRow=row;activeDepth=16;
        if(wait_vblank()!=kIOReturnSuccess)return false;
    } else initialBacklight=4096;
    if(forceColdStart)nativeMode=coldMode;
    publishTimings();
    powerControlSupported=true;
    IOLog("[tegra-lcd] prepared boot=%u cold=%u base=0x%x stride=%u owned-buffer=%u\n",initiallyPowered,forceColdStart,base,row,ownBuffer);
    setProperty("LCDController","Tegra30 DC1");setProperty("LCDPanelTransport","RGB/SN75LVDS83B/LVDS");
    setProperty("LCDColdStartSupported",true);setProperty("LCDPowerControlSupported",true);
    setProperty("LCDBacklightSupported",true);setProperty("LCDScanoutAddress",base,32);
    setProperty("LCDOwnsScanoutMemory",ownBuffer);
    return true;
}
void Tegra30LCD::joinPowerTree(IOService *provider) {
#if defined(TEGRA30_POWER)
    clockController->joinPMtree(this);
#else
    IOLCDController::joinPowerTree(provider);
#endif
}
bool Tegra30LCD::preparePWM() {
#if defined(TEGRA30_POWER)
    return clockController && clockClaimed && clockController->prepareDisplayPWM(this,clocks);
#else
    return TegraLCD::enablePWM(*this,clocks);
#endif
}
bool Tegra30LCD::switchClocks(bool on) {
#if defined(TEGRA30_POWER)
    return clockController && clockClaimed &&
        clockController->setDisplayPower(this,on,nativeMode.pixelClockHz,clocks);
#else
    return TegraLCD::disableClocks(*this,clocks) &&
        (!on || TegraLCD::enableClocks(*this,clocks,nativeMode.pixelClockHz));
#endif
}
IOReturn Tegra30LCD::set_controller_power(bool on) {
    ownsController=true;
    if(!on) {
        configured=false;
        // Include rails touched by a failed prepare in recovery as well.
        IOReturn panelError=panel.power(*this,false);
        bool stopped=switchClocks(false);
        return !stopped?kIOReturnIOError:panelError;
    }
    if(!switchClocks(true)) {
        IOLog("[tegra-lcd] clock/reset failed osc=%x pll=%x reset=%x clock=%x\n",
            readBank(TegraLCD::CAR,0x50),readBank(TegraLCD::CAR,0xd0),readBank(TegraLCD::CAR,4),readBank(TegraLCD::CAR,0x10));
        return kIOReturnIOError;
    }
    if(!panel.prepare(*this,clocks.pwmRate,false)) {IOLog("[tegra-lcd] panel pads failed\n");return kIOReturnIOError;}
    nativeMode.pixelClockHz=clocks.pixelRate;
    return kIOReturnSuccess;
}
IOReturn Tegra30LCD::initialize_controller() {
    if(!clocks.accessible)return kIOReturnNotReady;
    if(clearScanout) {
        bzero((void *)scanoutCPU,bytes);OSSynchronizeIO();clearScanout=false;
    }
    LCD::Mode scan=nativeMode;
    if(activeDepth==32 && (base==presentationBase[0] || base==presentationBase[1] ||
       (directScanout.current() && base==directBase))) {
        scan.rowBytes=activeRow;scan.depth=32;
    }
    if(!TegraLCD::programMode(*this,scan,base,clocks.shiftDivider,reverse))return kIOReturnBadArgument;
    configured=true;activeRow=scan.rowBytes;activeDepth=scan.depth;
    setProperty("LCDScanoutPixelDepth",activeDepth,32);setProperty("LCDScanoutRowBytes",activeRow,32);
    publishTimings();
    return kIOReturnSuccess;
}
IOReturn Tegra30LCD::set_panel_power(bool on) {return panel.power(*this,on);}
IOReturn Tegra30LCD::set_scanout(bool on) {
    if(!clocks.accessible)return on?kIOReturnNotReady:kIOReturnSuccess;
    return TegraLCD::setScanning(*this,on)?kIOReturnSuccess:kIOReturnTimeout;
}
bool Tegra30LCD::presentationUsesVBlankIRQ() const {
#if TEGRA30_LCD_IRQ_WAIT
    return ml_get_max_cpus()==1 && vblankIRQAvailable();
#else
    return false;
#endif
}
IOReturn Tegra30LCD::wait_vblank() {
    return wait_scan_boundary(0,0,0,false);
}
IOReturn Tegra30LCD::wait_scan_boundary(uint32_t address,uint32_t stride,uint32_t depth,bool changed) {
    if(!clocks.accessible)return kIOReturnNotReady;
    const unsigned cpus=(unsigned)ml_get_max_cpus();
#if TEGRA30_LCD_IRQ_WAIT
    // Keep the presentation gate held to exclude mode/power changes and
    // concurrent scanout ownership transfers. The IRQ filter wakes this
    // thread directly; workloop callbacks run after the transaction ends.
    if(cpus==1 && vblankIRQAvailable() && (read(TegraLCD::Mask)&TegraLCD::VBlank) &&
       (read(TegraLCD::Enable)&TegraLCD::VBlank)) {
        const uint32_t previous=irqSequence;
        // This path is UP-only: the filter has completed its automatic
        // provider mask before this thread can re-enable the level source.
        rearmVBlankIRQ();
        if(changed && TegraLCD::runningWindow(*this,address,stride,depth))return kIOReturnSuccess;
        uint64_t deadline=0;(clock_interval_to_deadline)(100,kMillisecondScale,&deadline);
        ++irqWaits;
        if(TegraLCD::awaitVBlankIRQ(&irqSequence,previous,deadline))return kIOReturnSuccess;
        ++irqWaitTimeouts;return kIOReturnTimeout;
    }
#endif
    const boolean_t interrupts=ml_set_interrupts_enabled(FALSE);
    uint32_t mask=read(TegraLCD::Mask),enable=read(TegraLCD::Enable);
    write(TegraLCD::Mask,0);write(TegraLCD::Enable,TegraLCD::VBlank);
    bool notify=false;
    if(TegraLCD::prepareScanBoundary(*this,address,stride,depth,changed,cpus,notify)) {
#if TEGRA30_PROFILE
        ++lcdAlreadyLatched;
#endif
        write(TegraLCD::Enable,enable);write(TegraLCD::Mask,mask);
        ml_set_interrupts_enabled(interrupts);
        if(notify)recordPolledVBlank();
        return kIOReturnSuccess;
    }
    ml_set_interrupts_enabled(interrupts);
    for(unsigned i=0;i<100;++i) {
        if(read(TegraLCD::Status)&TegraLCD::VBlank) {
            write(TegraLCD::Status,TegraLCD::VBlank);
            recordPolledVBlank();
            write(TegraLCD::Enable,enable);write(TegraLCD::Mask,mask);return kIOReturnSuccess;
        }
        delayMS(1);
    }
    IOLog("[tegra-lcd] VBlank timeout cmd=%x state=%x status=%x\n",read(TegraLCD::Command),read(0x41),read(TegraLCD::Status));
    write(TegraLCD::Enable,enable);write(TegraLCD::Mask,mask);
    return kIOReturnTimeout;
}
IOReturn Tegra30LCD::update_backlight(uint32_t level) {return panel.brightness(*this,level);}
bool Tegra30LCD::acknowledge_vblank() {
    if(!configured || !clocks.accessible || !(read(TegraLCD::Status)&TegraLCD::VBlank))return false;
    write(TegraLCD::Status,TegraLCD::VBlank);
#if TEGRA30_LCD_IRQ_WAIT
#if TEGRA30_PROFILE
    irqRecentTicks[irqSequence&7U]=mach_absolute_time();
#endif
    TegraLCD::signalVBlankIRQ(&irqSequence);
#endif
    return true;
}
void Tegra30LCD::enable_controller_interrupts(bool on) {
    if(!configured || !clocks.accessible)return;
    if(on)ownsController=true;
    write(TegraLCD::Mask,on?TegraLCD::VBlank:0);
    write(TegraLCD::Enable,on?TegraLCD::VBlank:0);
}
void Tegra30LCD::stop_hardware(IOService *) {
    bool safe=!ownsController;
    if(ownsController && banks[TegraLCD::CAR])safe=switchClocks(false);
    if(!ownsController && configured && clocks.accessible) {
        write(TegraLCD::Mask,savedMask);write(TegraLCD::Enable,savedEnable);
    }
    // Never free a DMA buffer while a failed reset could leave DC fetching it.
    if(scanoutMap)scanoutMap->release();scanoutMap=0;
    if(scanoutMemory) {
        if(safe || !ownBuffer) {
            if(prepared)scanoutMemory->complete(kIODirectionOut);
            scanoutMemory->release();
        } else IOLog("[tegra-lcd] reset unconfirmed: quarantining scanout memory\n");
    }
    scanoutMemory=0;scanoutCPU=0;prepared=false;configured=false;ownsController=false;
    for(unsigned i=0;i<2;++i) {
        if(presentationMemory[i]) {
            if(safe) {
                if(presentationPrepared[i])presentationMemory[i]->complete(kIODirectionOut);
                presentationMemory[i]->release();
            } else IOLog("[tegra-lcd] reset unconfirmed: quarantining presentation memory\n");
        }
        presentationMemory[i]=0;presentationCPU[i]=0;presentationBase[i]=0;presentationPrepared[i]=false;
    }
    if(!directScanout.release(safe,kIODirectionOut))
        IOLog("[tegra-lcd] reset/complete unconfirmed: quarantining direct scanout memory\n");
    directBase=0;
    for(unsigned i=0;i<TegraLCD::BankCount;++i) {
        banks[i]=0;if(maps[i])maps[i]->release();maps[i]=0;
    }
#if defined(TEGRA30_POWER)
    if(clockController) {
        if(clockClaimed)clockController->releaseDisplay(this);
        clockController->release();clockController=0;clockClaimed=false;
    }
#endif
}
IOReturn Tegra30LCD::program_hardware(const LCD::Mode &mode) {
    if(memcmp(&mode,&nativeMode,sizeof(mode)))return kIOReturnUnsupported;
    LCD::Mode current;
    if(!clocks.accessible || !TegraLCD::readMode(*this,base,activeRow,current,activeDepth))return kIOReturnNotReady;
    // The public panel mode remains fixed; a window's pixel format is an
    // internal scanout choice and does not change its timings or dimensions.
    current.rowBytes=nativeMode.rowBytes;current.depth=nativeMode.depth;
    current.pixelClockHz=measuredPixelClock();
    return !memcmp(&current,&nativeMode,sizeof(current))?kIOReturnSuccess:kIOReturnNotReady;
}

IOReturn Tegra30LCD::paint_test_pattern() {
    if(!scanoutCPU || !ownBuffer || !diagnosticRequested)return kIOReturnNotReady;
    static const uint16_t colors[8]={0xffff,0xffe0,0x07ff,0x07e0,0xf81f,0xf800,0x001f,0};
    volatile uint16_t *pixels=(volatile uint16_t *)scanoutCPU;
    for(unsigned y=0;y<nativeMode.height;++y)
        for(unsigned x=0;x<nativeMode.width;++x)pixels[y*(row/2)+x]=colors[x*8/nativeMode.width];
    OSSynchronizeIO();return kIOReturnSuccess;
}

IOReturn Tegra30LCD::finish_test_pattern() {
    if(!diagnosticRequested || !ownBuffer || !clocks.accessible)return kIOReturnNotReady;
    if(!bootBase)return kIOReturnSuccess; // no early video console on this boot
    uint32_t previous=base;
    write(TegraLCD::Access,0);write(TegraLCD::Header,16);
    write(TegraLCD::Base,bootBase);write(0x41,0x200);write(0x41,2);
    IOReturn error=wait_vblank();
    if(!error)error=wait_vblank(); // activation has passed a full frame boundary
    write(TegraLCD::Access,1);
    bool restored=read(TegraLCD::Base)==bootBase;
    write(TegraLCD::Access,0);
    if(!error && restored)base=bootBase;
    else {base=previous;return error?error:kIOReturnIOError;}
    setProperty("LCDScanoutAddress",base,32);
    setProperty("LCDOwnsScanoutMemory",false);
    setProperty("LCDDiagnosticBufferAddress",previous,32);
    IOLog("[tegra-lcd] console scanout restored base=0x%x test=0x%x\n",base,previous);
    // Keep the wired diagnostic descriptor until stop/reset; no early DMA free.
    return kIOReturnSuccess;
}

bool Tegra30LCD::createPresentation() {
    boot_args *args=(boot_args *)PE_state.bootArgs;
    if(!args)return false;
    presentationRow=nativeMode.width*4;presentationBytes=presentationRow*nativeMode.height;
    for(unsigned i=0;i<2;++i) {
        if(presentationMemory[i])continue;
#if TEGRA30_FRAME_CAPTURE
        const uint64_t allocationStart=mach_absolute_time();
#endif
        IOBufferMemoryDescriptor *memory=IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
            kernel_task,kIODirectionOut|kIOMemoryPhysicallyContiguous|kIOMemoryMapperNone|
            kIOMapCopybackCache,presentationBytes,0xfffff000ULL);
        if(!memory)return false;
#if TEGRA30_FRAME_CAPTURE
        const uint64_t allocated=mach_absolute_time();
#endif
        IOReturn error=memory->prepare(kIODirectionOut);
        if(error) {memory->release();return false;}
        ScanoutSegments segments(*memory);uint32_t address=0;
        void *cpu=memory->getBytesNoCopy();
        if(!cpu || !LCD::contiguousScanout(segments,presentationBytes,args->physBase,args->memSize,address)) {
            memory->complete(kIODirectionOut);memory->release();return false;
        }
        presentationMemory[i]=memory;presentationPrepared[i]=true;presentationBase[i]=address;presentationCPU[i]=cpu;
#if TEGRA30_FRAME_CAPTURE
        uint64_t allocationNS,prepareNS;
        (absolutetime_to_nanoseconds)(allocated-allocationStart,&allocationNS);
        (absolutetime_to_nanoseconds)(mach_absolute_time()-allocated,&prepareNS);
        IOLog("[lcd-startup] presentation=%u bytes=%u allocate-us=%llu prepare-us=%llu\n",
            i,presentationBytes,allocationNS/1000,prepareNS/1000);
#endif
    }
    setProperty("LCDPresentationAddress",presentationBase[0],32);
    setProperty("LCDPresentationBackAddress",presentationBase[1],32);return true;
}
IOReturn Tegra30LCD::activateScanout(uint32_t address,uint32_t stride,uint32_t depth) {
#if TEGRA30_PROFILE && TEGRA30_LCD_IRQ_WAIT
    const uint32_t firstIRQ=irqSequence;const uint64_t began=mach_absolute_time();
#endif
    uint32_t error=0;
    TegraLCD::Activation result=TegraLCD::activateWindow(*this,address,stride,depth,reverse,error);
    if(result!=TegraLCD::WindowLatched) {
#if TEGRA30_PROFILE && TEGRA30_LCD_IRQ_WAIT
        static unsigned failureLogs;
        if(failureLogs++<8) {
            const uint32_t access=read(TegraLCD::Access),header=read(TegraLCD::Header);
            write(TegraLCD::Access,1);write(TegraLCD::Header,16);
            const uint32_t actual=read(TegraLCD::Base),actualRow=read(TegraLCD::Stride),actualDepth=read(TegraLCD::Depth);
            write(TegraLCD::Header,header);write(TegraLCD::Access,access);
            uint64_t edges[8];uint32_t lastIRQ;
            const boolean_t enabled=ml_set_interrupts_enabled(FALSE);
            lastIRQ=irqSequence;
            for(unsigned i=0;i<8;++i)edges[i]=irqRecentTicks[(lastIRQ+i)&7U];
            ml_set_interrupts_enabled(enabled);
            uint64_t elapsed;(absolutetime_to_nanoseconds)(mach_absolute_time()-began,&elapsed);
            IOLog("[tegra-lcd] activation failure result=%u error=%x old=%x requested=%x actual=%x row=%x/%x depth=%x/%u state=%x status=%x mask=%x enable=%x elapsed-us=%llu irq=%u/%u\n",
                (unsigned)result,error,base,address,actual,actualRow,stride,actualDepth,depth,read(0x41),
                read(TegraLCD::Status),read(TegraLCD::Mask),read(TegraLCD::Enable),elapsed/1000,firstIRQ,lastIRQ);
            IOLog("[tegra-lcd] activation IRQ ticks oldest-first=%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu\n",
                edges[0],edges[1],edges[2],edges[3],edges[4],edges[5],edges[6],edges[7]);
        }
#endif
        return error?(IOReturn)error:result==TegraLCD::InvalidWindow?kIOReturnBadArgument:kIOReturnIOError;
    }
    base=address;activeRow=stride;activeDepth=depth;
    setProperty("LCDScanoutAddress",base,32);setProperty("LCDScanoutPixelDepth",depth,32);
    setProperty("LCDScanoutRowBytes",stride,32);
    setProperty("LCDOwnsScanoutMemory",(base==presentationBase[0] || base==presentationBase[1]));return kIOReturnSuccess;
}
IOReturn Tegra30LCD::present_pixels(const LCD::Pixels &pixels,IOBufferMemoryDescriptor *memory,bool memoryPublished) {
    if(!clocks.accessible || !configured || directScanout.failed())return kIOReturnNotReady;
    const uint64_t begin=mach_absolute_time();
    bool direct=false;uint32_t address=0;
#if TEGRA30_LCD_GPU_HANDOFF
    memoryPublished=memoryPublished && memory && memory->getBytesNoCopy()==pixels.address &&
        memory->getLength()>=pixels.bytes;
#else
    memoryPublished=false;
#endif
    boot_args *args=(boot_args *)PE_state.bootArgs;
    // Only a kernel-owned, full-size immutable snapshot is eligible. Resolve
    // and verify every physical segment; never accept an address from a client.
    if(memory && args && pixels.format==LCD::BGRA && pixels.rowBytes==nativeMode.width*4 &&
       memory->getBytesNoCopy()==pixels.address && memory->getLength()>=pixels.bytes &&
       directScanout.begin(memory,kIODirectionOut)) {
        ScanoutSegments segments(*memory);
        direct=LCD::contiguousScanout(segments,pixels.rowBytes*pixels.height,
            args->physBase,args->memSize,address);
        if(!direct && !directScanout.cancel(kIODirectionOut))return kIOReturnIOError;
    }
    if(direct) {
        IOReturn result=memoryPublished?kIOReturnSuccess:
            memory->performOperation(kIOMemoryIncoherentIOStore,0,pixels.rowBytes*pixels.height);
        if(result) {directScanout.cancel(kIODirectionOut);return result;}
        OSSynchronizeIO();const uint64_t copied=mach_absolute_time();
        result=activateScanout(address,pixels.rowBytes,32);
        if(result) {directScanout.activationFailed();return result;}
        // A failed completion retains the retired descriptor and stops later
        // submissions. The newly latched descriptor remains held as well.
        if(!directScanout.commit(kIODirectionOut))
            IOLog("[tegra-lcd] direct scanout completion failed: quarantining retired memory\n");
        directBase=address;directNeedsCPURefresh=memoryPublished;++directFrames;
        copyTicks+=copied-begin;latchTicks+=mach_absolute_time()-copied;
    } else {
        // A contiguous lease can be rejected after a GPU-only handoff was
        // requested. The copy fallback is a real CPU read of that same image.
        if(memoryPublished) {
            IOReturn result=memory->performOperation(kIOMemoryIncoherentIOFlush,0,pixels.rowBytes*pixels.height);
            if(result)return result;
        }
        if(!createPresentation())return kIOReturnNoMemory;
        // Never overwrite the buffer DC is currently scanning. The completed
        // frame becomes visible only after the hardware activation boundary.
        unsigned next=base==presentationBase[0]?1:0;
        LCD::copyBGRA(presentationCPU[next],presentationRow,pixels);
        // DC fetches physical RAM without CPU cache snooping. Publish dirty
        // pixels before activation, preserving the active image on failure.
        IOReturn result=presentationMemory[next]->performOperation(kIOMemoryIncoherentIOStore,0,presentationBytes);
        if(result)return result;
        OSSynchronizeIO();const uint64_t copied=mach_absolute_time();
        result=activateScanout(presentationBase[next],presentationRow,32);
        if(result) {directScanout.activationFailed();return result;}
        copyTicks+=copied-begin;latchTicks+=mach_absolute_time()-copied;
        directScanout.release(true,kIODirectionOut);directBase=0;directNeedsCPURefresh=false;
    }
    ++presentedFrames;
    setProperty("LCDOwnsScanoutMemory",true);
    setProperty("LCDScanoutLeaseFault",directScanout.failed());
    if(presentedFrames<=4 || !(presentedFrames&7U)) {
        uint64_t ns;
        setProperty("LCDPresentedFrames",presentedFrames,64);
#if TEGRA30_LCD_IRQ_WAIT
        setProperty("LCDIRQWaits",irqWaits,64);
        setProperty("LCDIRQWaitTimeouts",irqWaitTimeouts,64);
#endif
        setProperty("LCDDirectScanoutFrames",directFrames,64);
        (absolutetime_to_nanoseconds)(copyTicks,&ns);setProperty("LCDPixelCopyTimeNS",ns,64);
        (absolutetime_to_nanoseconds)(latchTicks,&ns);setProperty("LCDLatchTimeNS",ns,64);
    }
    return kIOReturnSuccess;
}
IOReturn Tegra30LCD::restore_boot_console() {
    if(!bootBase || !clocks.accessible || !configured)return kIOReturnNotReady;
    IOReturn result=activateScanout(bootBase,row,16);
    if(!result) {directScanout.release(true,kIODirectionOut);directBase=0;directNeedsCPURefresh=false;}
    return result;
}
bool Tegra30LCD::preserved_presentation() {
    if(!presentedFrames || !configured || !clocks.accessible || activeDepth!=32 ||
       activeRow!=nativeMode.width*4 || (base!=presentationBase[0] && base!=presentationBase[1] &&
       !(directScanout.current() && base==directBase)))return false;
    LCD::Mode restored;
    return TegraLCD::readMode(*this,base,activeRow,restored,activeDepth);
}
IOReturn Tegra30LCD::copy_scanout(void *destination,uint32_t capacity,LCD::CaptureInfo &info) {
    if(!clocks.accessible || !configured || capacity<bytes) {
        static unsigned failures;
        if(failures++<8)IOLog("[tegra-lcd] capture not ready clock=%u configured=%u capacity=%u/%u\n",
            clocks.accessible,configured,capacity,bytes);
        return kIOReturnNotReady;
    }
    // Read the active bank, not the pending shadow address or a default
    // IOSurface. The LCD workloop excludes flips while these bytes are copied.
    const uint32_t access=read(TegraLCD::Access),header=read(TegraLCD::Header);
    write(TegraLCD::Access,1);write(TegraLCD::Header,16);
    const uint32_t address=read(TegraLCD::Base),stride=read(TegraLCD::Stride);
    const uint32_t options=read(TegraLCD::Options),command=read(TegraLCD::Command),depth=read(TegraLCD::Depth);
    write(TegraLCD::Header,header);write(TegraLCD::Access,access);
    const volatile uint8_t *source=0;
    if(address==base && address==bootBase)source=(const volatile uint8_t *)scanoutCPU;
    for(unsigned i=0;i<2;++i)if(address==base && address==presentationBase[i])source=(const volatile uint8_t *)presentationCPU[i];
    if(address==base && address==directBase && directScanout.current()) {
        if(directNeedsCPURefresh) {
            IOReturn result=directScanout.current()->performOperation(kIOMemoryIncoherentIOFlush,0,activeRow*nativeMode.height);
            if(result)return result;
            directNeedsCPURefresh=false;
        }
        source=(const volatile uint8_t *)directScanout.current()->getBytesNoCopy();
    }
    if(!source || stride!=activeRow || depth!=(activeDepth==16?6U:12U)) {
        static unsigned failures;
        if(failures++<8)IOLog("[tegra-lcd] capture mismatch base=%x/%x stride=%x/%x depth=%x/%u source=%u\n",
            address,base,stride,activeRow,depth,activeDepth,source!=0);
        return kIOReturnNotReady;
    }
    OSSynchronizeIO();uint8_t *out=(uint8_t *)destination;
    // Preserve the existing RGB565 diagnostic ABI. BGRA is converted only
    // for an explicit capture, never as part of normal presentation.
    if(activeDepth==32) {
        LCD::Pixels pixels={(const void *)source,nativeMode.width,nativeMode.height,
            activeRow,activeRow*nativeMode.height,LCD::BGRA};
        LCD::copy565(destination,row,pixels);
    } else for(uint32_t i=0;i<bytes;++i)out[i]=source[i];
    info.version=1;info.width=nativeMode.width;info.height=nativeMode.height;
    info.rowBytes=row;info.bytes=bytes;info.depth=16;info.options=options;
    info.scanout=address;info.command=command;info.pwm=readBank(TegraLCD::PWM,0);
    info.panelSignals=((readBank(TegraLCD::GPIO,Nexus7LCD::gpioOffset(Nexus7LCD::PanelRail,0x20))>>(Nexus7LCD::PanelRail%8))&1U)|
        (((readBank(TegraLCD::GPIO,Nexus7LCD::gpioOffset(Nexus7LCD::BridgeEnable,0x20))>>(Nexus7LCD::BridgeEnable%8))&1U)<<1);
    return kIOReturnSuccess;
}
