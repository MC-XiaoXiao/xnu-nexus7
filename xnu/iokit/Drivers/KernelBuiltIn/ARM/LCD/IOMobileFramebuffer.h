/* SPDX-License-Identifier: BSD-2-Clause
 * iOS6 user-client wire subset; not Apple's private kernel vtable ABI.
 */
#ifndef LCD_MOBILE_FRAMEBUFFER_H
#define LCD_MOBILE_FRAMEBUFFER_H
#include "IOLCDController.h"
#include "MobileFramebufferABI.h"
#include <IOKit/IOUserClient.h>
class IOMobileFramebufferUserClient;
class IOInterruptEventSource;
class IOMobileFramebuffer : public IOService {
    OSDeclareAbstractStructors(IOMobileFramebuffer)
    friend class IOMobileFramebufferUserClient;
    IOCommandGate *gate;
    bool online,gateAdded,consoleReleased,displayPaused;
    IOLock *signalLock;
    IOTimerEventSource *swapTimer;
    IOInterruptEventSource *producerEvent;
    bool swapTimerAdded,producerEventAdded,signalsOnline;
    uint32_t nextTransaction;
    uint32_t lastPresentedTransaction; // LCD-gate serialized, global across clients.
    uint32_t swapWaiters; // Drain before the command gate/workloop is removed.
    uint64_t vblankSent,vblankCoalesced,vblankErrors;
    struct SignalSlot {uintptr_t owner;uint32_t transaction,mask;} signals[8];
    IOMobileFramebufferUserClient *clients[8];
    static IOReturn command(OSObject *,void *,void *,void *,void *);
    static void vblank(OSObject *,IOLCDController *,const LCD::VBlank &);
    static void swapTick(OSObject *,IOTimerEventSource *);
    static void producerReady(OSObject *,IOInterruptEventSource *,int);
    void updateSignalSlot(IOMobileFramebufferUserClient *,uint32_t);
#if TEGRA30_LCD_WAIT_CACHE
    void rememberReleasedWaits();
#endif
    enum Operation { AddClient,DropClient,Method,Notification,Shutdown };
    void releaseResources();
protected:
    IOLCDController *lcd;
    LCD::Mode mode;
    uint32_t defaultSurface;
    uint32_t displayID;
    uint64_t refreshInterval; // Configured scan timing, in mach absolute ticks.
    virtual bool start_surfaces()=0;
    virtual void stop_surfaces()=0;
    // Called under the LCD gate after the last native display client leaves.
    // Copied scanout may stay visible, but no subsequent client inherits planes.
    virtual bool reset_frame_state() {return true;}
    // A copying backend releases producer storage once its owned scanout
    // has latched, even while the copied image remains on the panel.
    virtual bool retains_scanout_surface() const {return true;}
    virtual bool retains_transaction(uint32_t id) const {
        return retains_scanout_surface() && lastPresentedTransaction==id;
    }
    void releaseConsole();
    virtual bool publish_gpu_notifications() {return true;}
    virtual void unpublish_gpu_notifications() {}
    static IOReturn enqueueProducerSignal(IOService *,uintptr_t,uint32_t,uint32_t,bool);
    virtual IOReturn retain_frame(task_t,const MobileFB::Frame &,void **out) {
        if(out)*out=0;return kIOReturnUnsupported;
    }
    virtual IOReturn present_retained_frame(void *) {return kIOReturnUnsupported;}
#if TEGRA30_LCD_COPY_RELEASE
    // A successful preparation may release producer storage independently
    // of the later presentation fence. The token must own every pixel then.
    virtual IOReturn prepare_retained_transaction(void *,uint32_t,bool &released) {
        released=false;return kIOReturnSuccess;
    }
#endif
    virtual IOReturn present_retained_transaction(void *frame,uint32_t) {return present_retained_frame(frame);}
    virtual bool release_frame(void *) {return true;}
    virtual IOReturn present_surface(task_t,uint32_t)=0;
    virtual IOReturn present_layer_surface(task_t task,uint32_t surface,uint32_t layer) {
        return layer?kIOReturnUnsupported:present_surface(task,surface);
    }
    virtual IOReturn wait_surface(task_t,uint32_t) {return kIOReturnUnsupported;}
    // Native selector28 returns the panel's integer dot-pitch metadata.
    // Zero means unavailable; callers must not receive an invented density.
    virtual uint32_t dot_pitch() const {return 0;}
    virtual IOReturn present_frame(task_t t,const MobileFB::Frame &f) {
        if(f.layers[1].surface || f.layers[2].surface)return kIOReturnUnsupported;
        return present_surface(t,f.layers[0].surface);
    }
public:
    virtual bool init(OSDictionary * =0);
    virtual bool start(IOService *);
    virtual void stop(IOService *);
    virtual void free();
    virtual IOWorkLoop *getWorkLoop() const;
    virtual IOReturn newUserClient(task_t,void *,UInt32,OSDictionary *,IOUserClient **);
};
class AppleCLCD : public IOMobileFramebuffer {
    OSDeclareAbstractStructors(AppleCLCD)
};
#endif
