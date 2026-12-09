/* SPDX-License-Identifier: BSD-2-Clause */
#include "IOLCDController.h"
#include <IOKit/IOLib.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/IOCommandGate.h>
#include <IOKit/IOFilterInterruptEventSource.h>
#include <IOKit/pwr_mgt/IOPM.h>
#include <mach/mach_time.h>
OSDefineMetaClassAndAbstractStructors(IOLCDController,IOService)

bool IOLCDController::init(OSDictionary *p) {
    diagnosticTimer=0;diagnosticPhase=0;diagnosticSequence=0;diagnosticAdded=diagnosticRequested=false;
    loop=0;gate=0;interrupt=0;vblankOwner=0;vblankAction=0;
    online=hardwareStarted=gateAdded=interruptAdded=false;
    powerControlSupported=initiallyPowered=powerActive=pmStarted=false;
    initialPanelPowered=true;forceColdStart=false;
    initialBacklight=0;lastPowerError=kIOReturnSuccess;vblankContinuous=false;power.reset();
    presentationManaged=false;
    bzero(&nativeMode,sizeof(nativeMode));vblank.reset();
    return IOService::init(p);
}
bool IOLCDController::start(IOService *p) {
    if(!IOService::start(p))return false;
    loop=IOWorkLoop::workLoop();
    if(!loop)goto fail;
    gate=IOCommandGate::commandGate(this,command);
    if(!gate || loop->addEventSource(gate)!=kIOReturnSuccess)goto fail;
    gateAdded=true;
    /* stop_hardware must also handle a partially completed startup. */
    hardwareStarted=true;
    if(!start_hardware(p) || !LCD::validMode(nativeMode)) {
        IOLog("[lcd] hardware preparation failed\n");goto fail;
    }
    interrupt=IOFilterInterruptEventSource::filterInterruptEventSource(
        this,interruptAction,filter,p,0);
    if(!interrupt || loop->addEventSource(interrupt)!=kIOReturnSuccess)goto fail;
    interruptAdded=true;
    online=true;
    if(powerControlSupported) {
        powerActive=true;
        if(initiallyPowered)power.adopt(initialBacklight,initialPanelPowered);
        else power.setBrightness(*this,initialBacklight);
        if(forceColdStart && transition(LCD::Off)!=kIOReturnSuccess)goto fail;
        if(transition(LCD::PanelOn)!=kIOReturnSuccess)goto fail;
        PMinit();pmStarted=true;
        joinPowerTree(p);
        IOPMPowerState states[3];bzero(states,sizeof(states));
        for(unsigned i=0;i<3;++i)states[i].version=1;
        states[1].capabilityFlags=kIOPMDeviceUsable;
        states[2].capabilityFlags=kIOPMDeviceUsable;
        states[1].outputPowerCharacter=states[2].outputPowerCharacter=kIOPMPowerOn;
        states[1].inputPowerRequirement=states[2].inputPowerRequirement=kIOPMPowerOn;
        if(registerPowerDriver(this,states,3)!=kIOReturnSuccess)goto fail;
        changePowerStateTo(LCD::PanelOn);
    } else interrupts(true);
    setProperty("Built-In",true);
    setProperty("LCDWidth",nativeMode.width,32);setProperty("LCDHeight",nativeMode.height,32);
    setProperty("LCDDepth",nativeMode.depth,32);setProperty("LCDRowBytes",nativeMode.rowBytes,32);
    setProperty("LCDVBlankSource","hardware-interrupt");
    setProperty("LCDFramebufferAdapterAttached",false);
    registerService();
    if(diagnosticRequested)startDiagnostics();
    return true;
fail:
    releaseResources();return false;
}
IOReturn IOLCDController::command(OSObject *o,void *request,void *a,void *b,void *d) {
    IOLCDController *c=OSDynamicCast(IOLCDController,o);
    if(!c)return kIOReturnBadArgument;
    Request r=(Request)(uintptr_t)request;
    if(r==Shutdown) {
        c->online=false;
        if(c->powerActive)c->transition(LCD::Off);
        else if(c->hardwareStarted)c->interrupts(false);
        c->powerActive=false;
        c->vblankAction=0;
        if(c->vblankOwner)c->vblankOwner->release();c->vblankOwner=0;
        return kIOReturnSuccess;
    }
    if(!c->online)return kIOReturnNotReady;
    switch(r) {
    case GetMode: *(LCD::Mode *)a=c->nativeMode;return kIOReturnSuccess;
    case GetVBlank: *(LCD::VBlank *)a=c->vblank;return kIOReturnSuccess;
    case GetScanoutMemory:
        *(bool *)b=c->retains_scanout_memory((IOBufferMemoryDescriptor *)a);return kIOReturnSuccess;
    case SetMode:
        if(!LCD::validMode(*(LCD::Mode *)a))return kIOReturnBadArgument;
        if(c->powerActive && !c->power.scanningActive())return kIOReturnNotReady;
        return c->program_hardware(*(LCD::Mode *)a);
    case SetPower: return c->powerActive?c->transition(*(bool *)a?LCD::PanelOn:LCD::Off):
        c->do_power_state_change(*(bool *)a);
    case SetPowerState: return c->powerActive?c->transition(*(LCD::PowerState *)a):kIOReturnUnsupported;
    case GetPowerState:
        if(!c->powerActive)return kIOReturnUnsupported;
        *(LCD::PowerState *)a=c->power.state();return kIOReturnSuccess;
    case SetBacklight: return c->powerActive?c->power.setBrightness(*c,*(uint32_t *)a):
        c->update_backlight(*(uint32_t *)a);
    case SetPresentationManaged:
        // Attaching a client must leave the boot console visible. Only a
        // subsequent power-down arms the first-frame backlight hold.
        if(!*(bool *)a && c->powerActive) {
            IOReturn error=c->power.setVisible(*c,true);if(error)return error;
        }
        c->presentationManaged=*(bool *)a;return kIOReturnSuccess;
    case SetHandler: {
        OSObject *owner=(OSObject *)a;
        VBlankAction action=*(VBlankAction *)b;
        if((owner!=0)!=(action!=0))return kIOReturnBadArgument;
        if(owner)owner->retain();
        if(c->vblankOwner)c->vblankOwner->release();
        c->vblankOwner=owner;c->vblankAction=action;return kIOReturnSuccess;
    }
    case CopyScanout: {
        LCD::CaptureInfo &info=*(LCD::CaptureInfo *)d;
        bzero(&info,sizeof(info));
        IOReturn error=c->copy_scanout(a,(uint32_t)(uintptr_t)b,info);
        if(error)return error;
        info.powerState=c->powerActive?c->power.state():LCD::PowerFault;
        info.vblankLow=(uint32_t)c->vblank.sequence;info.vblankHigh=(uint32_t)(c->vblank.sequence>>32);
        return kIOReturnSuccess;
    }
    case PresentPixels:
    case RestoreConsole: {
        if(c->diagnosticRequested)return kIOReturnBusy;
        if(!c->powerActive || !c->power.scanningActive())return kIOReturnNotReady;
        if(r==PresentPixels && !LCD::validPixels(*(LCD::Pixels *)a,c->nativeMode))return kIOReturnBadArgument;
        const bool irqWait=c->presentationUsesVBlankIRQ();
        if(!irqWait)c->interrupts(false);
        IOReturn error=r==PresentPixels?c->present_pixels(*(LCD::Pixels *)a,(IOBufferMemoryDescriptor *)b,d!=0):c->restore_boot_console();
        c->interrupts(true);
        // The backend has confirmed the active bank after a full scan
        // boundary. Brightness requests made during wake cannot reveal an
        // old/empty buffer before this point.
        if(!error && c->presentationManaged)error=c->power.setVisible(*c,true);
        return error;
    }
    default:return kIOReturnUnsupported;
    }
}
bool IOLCDController::filter(OSObject *o,IOFilterInterruptEventSource *) {
    IOLCDController *c=(IOLCDController *)o;
    return c->acknowledge_vblank();
}
void IOLCDController::interruptAction(OSObject *o,IOInterruptEventSource *,int count) {
    IOLCDController *c=(IOLCDController *)o;
    if(!c->online || (c->powerActive && !c->power.scanningActive()) ||
       !c->vblank.record(count,mach_absolute_time(),c->vblankContinuous))return;
    c->vblankContinuous=true;
    if(c->vblankOwner && c->vblankAction) {
        OSObject *owner=c->vblankOwner;owner->retain();
        c->vblankAction(owner,c,c->vblank);owner->release();
    }
}
void IOLCDController::recordPolledVBlank() {
    // The backend already acknowledged this real hardware edge while the
    // controller IRQ was masked. Queue its normal workloop action directly:
    // running the filter again would find no status bit. Delivery waits for
    // the current presentation/power gate to finish, without losing the edge
    // or reentering the framebuffer halfway through a scanout transaction.
    if(online && interrupt)interrupt->signalInterrupt();
}
void IOLCDController::rearmVBlankIRQ() {
    // Level event sources auto-disable after the filter. A presentation
    // holds our gate, so its next IRQ cannot depend on checkForWork running.
    if(vblankIRQAvailable() && interrupt)interrupt->enable();
}
void IOLCDController::releaseResources() {
    stopDiagnostics();
    if(pmStarted) {PMstop();pmStarted=false;}
    if(gateAdded)gate->runAction(command,(void *)Shutdown);
    else if(hardwareStarted)enable_controller_interrupts(false);
    if(interruptAdded)loop->removeEventSource(interrupt);
    interruptAdded=false;
    /* Releasing unregisters the provider IRQ before MMIO mappings disappear. */
    if(interrupt)interrupt->release();interrupt=0;
    if(hardwareStarted)stop_hardware(getProvider());hardwareStarted=false;
    if(gateAdded)loop->removeEventSource(gate);gateAdded=false;
    if(gate)gate->release();gate=0;
    if(loop)loop->release();loop=0;
}
void IOLCDController::stop(IOService *p) {releaseResources();IOService::stop(p);}
void IOLCDController::free() {releaseResources();IOService::free();}
IOWorkLoop *IOLCDController::getWorkLoop() const {return loop;}
IOReturn IOLCDController::getDisplayMode(LCD::Mode *m) {
    if(!m)return kIOReturnBadArgument;
    return gate?gate->runAction(command,(void *)GetMode,m):kIOReturnNotReady;
}
IOReturn IOLCDController::getVBlank(LCD::VBlank *v) {
    if(!v)return kIOReturnBadArgument;
    return gate?gate->runAction(command,(void *)GetVBlank,v):kIOReturnNotReady;
}
IOReturn IOLCDController::setDisplayMode(const LCD::Mode *m) {
    if(!m)return kIOReturnBadArgument;
    return gate?gate->runAction(command,(void *)SetMode,(void *)m):kIOReturnNotReady;
}
IOReturn IOLCDController::setDisplayPower(bool on) {
    return gate?gate->runAction(command,(void *)SetPower,&on):kIOReturnNotReady;
}
IOReturn IOLCDController::setDisplayPowerState(LCD::PowerState state) {
    if(state>LCD::PanelOn)return kIOReturnBadArgument;
    return gate?gate->runAction(command,(void *)SetPowerState,&state):kIOReturnNotReady;
}
IOReturn IOLCDController::getDisplayPowerState(LCD::PowerState *state) {
    if(!state)return kIOReturnBadArgument;
    return gate?gate->runAction(command,(void *)GetPowerState,state):kIOReturnNotReady;
}
IOReturn IOLCDController::transition(LCD::PowerState state) {
    const bool wasScanning=power.scanningActive();
    lastPowerError=power.set(*this,state);
    if(!lastPowerError && presentationManaged && state!=LCD::PanelOn)
        lastPowerError=power.setVisible(*this,false);
    if(!lastPowerError && presentationManaged && state==LCD::PanelOn && preserved_presentation())
        lastPowerError=power.setVisible(*this,true);
    if(!wasScanning || !power.scanningActive()) {
        // Keep the hardware event sequence monotonic, but do not report an
        // entire sleep interval as a refresh period after power resumes.
        vblankContinuous=false;vblank.interval=0;
    }
    if(lastPowerError)IOLog("[lcd] transition %u failed: 0x%x actual=%u\n",state,lastPowerError,power.state());
    setProperty("LCDPowerState",power.state(),32);
    setProperty("LCDLastPowerError",(uint32_t)lastPowerError,32);
    return lastPowerError;
}
void IOLCDController::interrupts(bool on) {
    if(on) {
        if(interrupt)interrupt->enable();
        enable_controller_interrupts(true);
    } else {
        enable_controller_interrupts(false);
        if(interrupt)interrupt->disable();
    }
}
IOReturn IOLCDController::setPowerState(unsigned long state,IOService *) {
    IOReturn error=state<=LCD::PanelOn?setDisplayPowerState((LCD::PowerState)state):kIOReturnBadArgument;
    if(error)IOLog("[lcd] power request %lu failed: 0x%x; see LCDLastPowerError\n",state,error);
    // The synchronous attempt has completed; errors do not fabricate an On state.
    return IOPMAckImplied;
}
unsigned long IOLCDController::initialPowerStateForDomainState(IOPMPowerFlags flags) {
    return flags&kIOPMPowerOn?LCD::PanelOn:LCD::Off;
}
void IOLCDController::joinPowerTree(IOService *provider) {provider->joinPMtree(this);}
IOReturn IOLCDController::setBacklight(uint32_t level) {
    if(level>65535)return kIOReturnBadArgument;
    return gate?gate->runAction(command,(void *)SetBacklight,&level):kIOReturnNotReady;
}
IOReturn IOLCDController::setVBlankHandler(OSObject *owner,VBlankAction action) {
    return gate?gate->runAction(command,(void *)SetHandler,owner,&action):kIOReturnNotReady;
}
IOReturn IOLCDController::program_hardware(const LCD::Mode &) {return kIOReturnUnsupported;}
IOReturn IOLCDController::do_power_state_change(bool) {return kIOReturnUnsupported;}
IOReturn IOLCDController::update_backlight(uint32_t) {return kIOReturnUnsupported;}
IOReturn IOLCDController::set_controller_power(bool) {return kIOReturnUnsupported;}
IOReturn IOLCDController::initialize_controller() {return kIOReturnUnsupported;}
IOReturn IOLCDController::set_panel_power(bool) {return kIOReturnUnsupported;}
IOReturn IOLCDController::set_scanout(bool) {return kIOReturnUnsupported;}
IOReturn IOLCDController::wait_vblank() {return kIOReturnUnsupported;}

IOReturn IOLCDController::paint_test_pattern() {return kIOReturnUnsupported;}

IOReturn IOLCDController::finish_test_pattern() {return kIOReturnUnsupported;}
IOReturn IOLCDController::presentPixels(const LCD::Pixels *p,IOBufferMemoryDescriptor *memory,bool memoryPublished) {
    if(!p)return kIOReturnBadArgument;
    return gate?gate->runAction(command,(void *)PresentPixels,(void *)p,memory,(void *)(uintptr_t)memoryPublished):kIOReturnNotReady;
}
bool IOLCDController::retainsScanoutMemory(IOBufferMemoryDescriptor *memory) {
    bool retained=true;
    if(!memory)return false;
    if(gate)gate->runAction(command,(void *)GetScanoutMemory,memory,&retained);
    return retained;
}
IOReturn IOLCDController::setPresentationManaged(bool managed) {
    return gate?gate->runAction(command,(void *)SetPresentationManaged,&managed):kIOReturnNotReady;
}
IOReturn IOLCDController::restoreBootConsole() {
    return gate?gate->runAction(command,(void *)RestoreConsole):kIOReturnNotReady;
}
IOReturn IOLCDController::present_pixels(const LCD::Pixels &,IOBufferMemoryDescriptor *,bool) {return kIOReturnUnsupported;}
IOReturn IOLCDController::restore_boot_console() {return kIOReturnUnsupported;}
IOReturn IOLCDController::copyScanout(void *p,uint32_t bytes,LCD::CaptureInfo *info) {
    if(!p || !bytes || !info)return kIOReturnBadArgument;
    return gate?gate->runAction(command,(void *)CopyScanout,p,(void *)(uintptr_t)bytes,info):kIOReturnNotReady;
}
IOReturn IOLCDController::copy_scanout(void *,uint32_t,LCD::CaptureInfo &) {return kIOReturnUnsupported;}
