/* SPDX-License-Identifier: BSD-2-Clause
 * IOKit device-vector bridge. pexpert retains the initialized GIC/LIC and
 * alone acknowledges/EOIs CPU interrupts; this driver never resets the GIC.
 */
#include <IOKit/IOInterruptController.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IOLib.h>
#include <libkern/c++/OSArray.h>
#include <libkern/c++/OSData.h>
#include <pexpert/arm/tegra30_irq.h>

class Tegra30InterruptController : public IOInterruptController {
    OSDeclareDefaultStructors(Tegra30InterruptController)
    bool installed;
    bool route(IOService *, int, unsigned * = 0);
    static void dispatch(void *, unsigned);
public:
    virtual bool init(OSDictionary * = 0);
    virtual bool start(IOService *);
    virtual void free();
    /* Root interrupt controllers cannot be hot-unplugged. */
    virtual bool requestTerminate(IOService *,IOOptionBits) {return false;}
    virtual IOReturn registerInterrupt(IOService *,int,void *,IOInterruptHandler,void *);
    virtual IOReturn unregisterInterrupt(IOService *,int);
    virtual IOReturn getInterruptType(IOService *,int,int *);
    virtual IOReturn enableInterrupt(IOService *,int);
    virtual IOReturn disableInterrupt(IOService *,int);
    virtual IOReturn causeInterrupt(IOService *,int);
    virtual void initVector(IOInterruptVectorNumber,IOInterruptVector *);
    virtual int getVectorType(IOInterruptVectorNumber,IOInterruptVector *);
    virtual void disableVectorHard(IOInterruptVectorNumber,IOInterruptVector *);
    virtual void enableVector(IOInterruptVectorNumber,IOInterruptVector *);
};
OSDefineMetaClassAndStructors(Tegra30InterruptController,IOInterruptController)

bool Tegra30InterruptController::init(OSDictionary *p) {
    vectors=0;controllerLock=0;installed=false;
    return IOInterruptController::init(p);
}
bool Tegra30InterruptController::start(IOService *p) {
    if(!IOInterruptController::start(p))return false;
    const OSSymbol *name=IODTInterruptControllerName(p);
    if(!name)return false;
    vectors=(IOInterruptVector *)IOMalloc(sizeof(*vectors)*Tegra30IRQCount);
    if(!vectors)return false;
    bzero(vectors,sizeof(*vectors)*Tegra30IRQCount);
    for(unsigned i=0;i<Tegra30IRQCount;++i) {
        vectors[i].interruptLock=IOLockAlloc();
        if(!vectors[i].interruptLock)return false;
    }
    if(!tegra30_install_io_irq_handler(this,dispatch))return false;
    installed=true;
    /* The platform registry retains this built-in, non-removable controller. */
    if(getPlatform()->registerInterruptController((OSSymbol *)name,this)!=kIOReturnSuccess) {
        tegra30_remove_io_irq_handler(this);installed=false;return false;
    }
    registerService();
    IOLog("[tegra-irq] IOKit device IRQs 33..191, CPU0, level high\n");
    return true;
}
void Tegra30InterruptController::free() {
    if(installed) {
        for(unsigned i=Tegra30FirstDeviceIRQ;i<Tegra30IRQCount;++i)
            if(vectors[i].interruptRegistered)tegra30_configure_io_irq(i,0);
        tegra30_remove_io_irq_handler(this);
    }
    if(vectors) {
        for(unsigned i=0;i<Tegra30IRQCount;++i)
            if(vectors[i].interruptLock)IOLockFree(vectors[i].interruptLock);
        IOFree(vectors,sizeof(*vectors)*Tegra30IRQCount);vectors=0;
    }
    IOInterruptController::free();
}
bool Tegra30InterruptController::route(IOService *nub,int source,unsigned *irq) {
    if(!installed || !nub || source<0)return false;
    /* IOFilterInterruptEventSource can mask its source in hard IRQ context.
     * Registry properties take a sleeping lock; use the mapping already
     * published by IOInterruptController::registerInterrupt instead. */
    for(unsigned id=Tegra30FirstDeviceIRQ;id<Tegra30IRQCount;++id) {
        IOInterruptVector *v=&vectors[id];
        if(v->interruptRegistered && v->nub==nub && v->source==source) {
            if(irq)*irq=id;
            return true;
        }
    }
    if(getPlatform()->atInterruptLevel())return false;
    OSArray *specs=OSDynamicCast(OSArray,nub->getProperty(gIOInterruptSpecifiersKey));
    OSData *spec=specs?OSDynamicCast(OSData,specs->getObject(source)):0;
    if(!spec || spec->getLength()!=sizeof(uint32_t))return false;
    uint32_t id;memcpy(&id,spec->getBytesNoCopy(),sizeof(id));
    if(id<Tegra30FirstDeviceIRQ || id>=Tegra30IRQCount)return false;
    if(irq)*irq=id;
    return true;
}
IOReturn Tegra30InterruptController::registerInterrupt(IOService *n,int s,void *t,IOInterruptHandler h,void *r) {
    if(!route(n,s) || !h)return kIOReturnBadArgument;
    return IOInterruptController::registerInterrupt(n,s,t,h,r);
}
IOReturn Tegra30InterruptController::unregisterInterrupt(IOService *n,int s) {
    if(!route(n,s))return kIOReturnBadArgument;
    return IOInterruptController::unregisterInterrupt(n,s);
}
IOReturn Tegra30InterruptController::getInterruptType(IOService *n,int s,int *type) {
    if(!route(n,s) || !type)return kIOReturnBadArgument;
    *type=kIOInterruptTypeLevel;return kIOReturnSuccess;
}
IOReturn Tegra30InterruptController::enableInterrupt(IOService *n,int s) {
    unsigned irq;
    if(!route(n,s,&irq) || !vectors[irq].interruptRegistered)return kIOReturnBadArgument;
    return IOInterruptController::enableInterrupt(n,s);
}
IOReturn Tegra30InterruptController::disableInterrupt(IOService *n,int s) {
    unsigned irq;
    if(!route(n,s,&irq))return kIOReturnBadArgument;
    IOReturn result=IOInterruptController::disableInterrupt(n,s);
    disableVectorHard(irq,&vectors[irq]);
    return result;
}
IOReturn Tegra30InterruptController::causeInterrupt(IOService *,int) {return kIOReturnUnsupported;}
void Tegra30InterruptController::initVector(IOInterruptVectorNumber n,IOInterruptVector *) {
    tegra30_configure_io_irq(n,0);
}
int Tegra30InterruptController::getVectorType(IOInterruptVectorNumber,IOInterruptVector *) {
    return kIOInterruptTypeLevel;
}
void Tegra30InterruptController::disableVectorHard(IOInterruptVectorNumber n,IOInterruptVector *v) {
    tegra30_configure_io_irq(n,0);v->interruptDisabledHard=1;
}
void Tegra30InterruptController::enableVector(IOInterruptVectorNumber n,IOInterruptVector *) {
    tegra30_configure_io_irq(n,1);
}
void Tegra30InterruptController::dispatch(void *target,unsigned irq) {
    Tegra30InterruptController *c=(Tegra30InterruptController *)target;
    IOInterruptVector *v=&c->vectors[irq];
    v->interruptActive=1;OSSynchronizeIO();
    if(v->interruptRegistered && !v->interruptDisabledSoft && v->handler)
        v->handler(v->target,v->refCon,v->nub,v->source);
    else c->disableVectorHard(irq,v);
    OSSynchronizeIO();v->interruptActive=0;
}
