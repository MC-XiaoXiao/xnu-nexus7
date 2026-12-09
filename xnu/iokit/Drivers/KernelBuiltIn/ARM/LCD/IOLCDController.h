/* SPDX-License-Identifier: BSD-2-Clause
 * Small LCD lifecycle modeled on iOS6 AppleCLCD/AppleDisplayPipe hooks.
 * This is a source-level extension boundary, not Apple's private binary ABI.
 */
#ifndef IOKIT_LCD_CONTROLLER_H
#define IOKIT_LCD_CONTROLLER_H
#include <IOKit/IOService.h>
#include "LCDMode.h"
#include "LCDPixels.h"
#include "LCDPowerSequence.h"
class IOTimerEventSource;
class IOWorkLoop;
class IOCommandGate;
class IOFilterInterruptEventSource;
class IOInterruptEventSource;
class IOBufferMemoryDescriptor;
class IOLCDController : public IOService, private LCD::PowerHooks {
    OSDeclareAbstractStructors(IOLCDController)
public:
    typedef void (*VBlankAction)(OSObject *,IOLCDController *,const LCD::VBlank &);
    virtual bool init(OSDictionary * = 0);
    virtual bool start(IOService *);
    virtual void stop(IOService *);
    virtual void free();
    virtual IOWorkLoop *getWorkLoop() const;
    IOReturn getDisplayMode(LCD::Mode *);
    IOReturn getVBlank(LCD::VBlank *);
    IOReturn setDisplayMode(const LCD::Mode *);
    IOReturn setDisplayPower(bool panelOn);
    IOReturn setDisplayPowerState(LCD::PowerState);
    IOReturn getDisplayPowerState(LCD::PowerState *);
    virtual IOReturn setPowerState(unsigned long,IOService *);
    virtual unsigned long initialPowerStateForDomainState(IOPMPowerFlags);
    IOReturn setBacklight(uint32_t level);
    // Published memory is a kernel-only promise: no CPU stores remain dirty,
    // and its producer/display lease prevents writes until scanout retires.
    IOReturn presentPixels(const LCD::Pixels *,IOBufferMemoryDescriptor * = 0,bool memoryPublished=false);
    // Failed queries retain ownership; only the controller can prove a
    // descriptor is no longer one of its possible DMA sources.
    bool retainsScanoutMemory(IOBufferMemoryDescriptor *);
    IOReturn setPresentationManaged(bool);
    IOReturn restoreBootConsole();
    IOReturn copyScanout(void *,uint32_t,LCD::CaptureInfo *);
    /* One kernel consumer, normally a future IOMobileFramebuffer adapter.
     * Callback runs on the workloop, must not block; owner is retained. */
    IOReturn setVBlankHandler(OSObject *owner,VBlankAction action);
protected:
    LCD::Mode nativeMode;
    bool powerControlSupported,initiallyPowered,initialPanelPowered,forceColdStart;
    uint32_t initialBacklight;
    bool diagnosticRequested;
    virtual bool start_hardware(IOService *) = 0;
    virtual void joinPowerTree(IOService *provider);
    virtual void stop_hardware(IOService *) = 0;
    virtual bool acknowledge_vblank() = 0; // IRQ context; acknowledge own cause
    virtual void enable_controller_interrupts(bool) = 0;
    virtual IOReturn program_hardware(const LCD::Mode &);
    virtual IOReturn do_power_state_change(bool);
    virtual IOReturn update_backlight(uint32_t);
    virtual IOReturn set_controller_power(bool);
    virtual IOReturn initialize_controller();
    virtual IOReturn set_panel_power(bool);
    virtual IOReturn set_scanout(bool);
    virtual IOReturn wait_vblank();
    // Backends opting in acknowledge/wake in the IRQ filter while our gate
    // keeps mode, power and DMA ownership changes serialized.
    virtual bool presentationUsesVBlankIRQ() const {return false;}
    // Queue a fresh hardware edge consumed while IRQ delivery is masked.
    // Counting and callbacks run after the current workloop gate returns.
    void recordPolledVBlank();
    bool vblankIRQAvailable() const {return online && interruptAdded;}
    void rearmVBlankIRQ();
    virtual IOReturn paint_test_pattern();
    virtual IOReturn finish_test_pattern();
    virtual IOReturn present_pixels(const LCD::Pixels &,IOBufferMemoryDescriptor *,bool);
    virtual bool retains_scanout_memory(IOBufferMemoryDescriptor *) const {return true;}
    // True only when owned pixels survived sleep and active-bank readback
    // confirms their restored format/address after the wake scan boundary.
    virtual bool preserved_presentation() {return false;}
    virtual IOReturn restore_boot_console();
    virtual IOReturn copy_scanout(void *,uint32_t,LCD::CaptureInfo &);
private:
    IOTimerEventSource *diagnosticTimer;
    unsigned diagnosticPhase;
    uint64_t diagnosticSequence;
    bool diagnosticAdded;
    void startDiagnostics();
    void stopDiagnostics();
    static void diagnosticTick(OSObject *,IOTimerEventSource *);
    IOWorkLoop *loop;
    IOCommandGate *gate;
    IOFilterInterruptEventSource *interrupt;
    bool online,hardwareStarted,gateAdded,interruptAdded;
    OSObject *vblankOwner;
    VBlankAction vblankAction;
    LCD::VBlank vblank;
    bool vblankContinuous;
    LCD::PowerSequence power;
    bool powerActive,pmStarted,presentationManaged;
    IOReturn lastPowerError;
    enum Request { GetMode,GetVBlank,SetMode,SetPower,SetBacklight,SetHandler,Shutdown,
        SetPowerState,GetPowerState,PresentPixels,RestoreConsole,CopyScanout,SetPresentationManaged,GetScanoutMemory };
    static IOReturn command(OSObject *,void *,void *,void *,void *);
    static bool filter(OSObject *,IOFilterInterruptEventSource *);
    static void interruptAction(OSObject *,IOInterruptEventSource *,int);
    void releaseResources();
    IOReturn transition(LCD::PowerState);
    IOReturn controllerPower(bool on) {return set_controller_power(on);}
    IOReturn initializeController() {return initialize_controller();}
    IOReturn panelPower(bool on) {return set_panel_power(on);}
    IOReturn scanout(bool on) {return set_scanout(on);}
    IOReturn waitFrame() {return wait_vblank();}
    void interrupts(bool);
    IOReturn backlight(uint32_t level) {return update_backlight(level);}
};
#endif
