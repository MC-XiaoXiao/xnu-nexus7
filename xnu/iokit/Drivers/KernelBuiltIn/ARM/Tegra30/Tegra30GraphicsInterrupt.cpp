/* SPDX-License-Identifier: BSD-2-Clause */
#include "Tegra30GraphicsInterrupt.h"
#include <IOKit/IOService.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/IOFilterInterruptEventSource.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <libkern/c++/OSArray.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSSymbol.h>
namespace TegraHost1x {
OSDefineMetaClassAndStructors(CompletionInterrupt,OSObject)
bool CompletionInterrupt::init() {
    nub=0;loop=0;source=0;guard=0;controllers=specifiers=0;target=0;action=0;
    registers=0;attached=online=false;return OSObject::init();
}
uint32_t CompletionInterrupt::read(void *p,uint32_t offset) {
    return *(volatile uint32_t *)(((CompletionInterrupt *)p)->registers+offset);
}
void CompletionInterrupt::write(void *p,uint32_t offset,uint32_t value) {
    *(volatile uint32_t *)(((CompletionInterrupt *)p)->registers+offset)=value;
}
void CompletionInterrupt::barrier(void *) {OSSynchronizeIO();}
CompletionInterrupt *CompletionInterrupt::create(IOService *nub,IOWorkLoop *loop,volatile uint8_t *registers,
    uint32_t bytes,uint32_t point,OSObject *target,void (*action)(OSObject *)) {
    CompletionInterrupt *result=new CompletionInterrupt;
    if(result && (!result->init() || !result->start(nub,loop,registers,bytes,point,target,action))) {
        result->stop();result->release();result=0;
    }
    return result;
}
bool CompletionInterrupt::start(IOService *n,IOWorkLoop *workloop,volatile uint8_t *window,uint32_t bytes,
    uint32_t point,OSObject *owner,void (*callback)(OSObject *)) {
    if(!n || !workloop || !window || ((uintptr_t)window&3) || bytes<0x3600 || !owner || !callback ||
       n->getProperty(gIOInterruptControllersKey) || n->getProperty(gIOInterruptSpecifiersKey))return false;
    guard=IOSimpleLockAlloc();if(!guard)return false;
    registers=window;
    ThresholdIRQ::Operations ops={this,read,write,barrier};
    if(!threshold.bind(ops,point))return false;
    IORegistryEntry *node=IORegistryEntry::fromPath("/arm-io/interrupt-controller",gIODTPlane);
    if(!node)return false;
    const OSSymbol *name=node->getProperty(gIODTPHandleKey)?IODTInterruptControllerName(node):0;
    node->release();if(!name)return false;
    const uint32_t irq=97; // Tegra30 host1x syncpt: GIC SPI65 +32.
    OSData *specifier=OSData::withBytes(&irq,sizeof(irq));
    controllers=OSArray::withCapacity(1);specifiers=OSArray::withCapacity(1);
    const bool route=specifier && controllers && specifiers && controllers->setObject(name) &&
        specifiers->setObject(specifier);
    name->release();if(specifier)specifier->release();if(!route)return false;
    nub=n;loop=workloop;target=owner;action=callback;
    if(!nub->setProperty(gIOInterruptControllersKey,controllers) ||
       !nub->setProperty(gIOInterruptSpecifiersKey,specifiers))return false;
    source=IOFilterInterruptEventSource::filterInterruptEventSource(this,fired,filter,nub,0);
    if(!source || loop->addEventSource(source)!=kIOReturnSuccess)return false;
    attached=online=true;source->enable();return true;
}
bool CompletionInterrupt::filter(OSObject *object,IOFilterInterruptEventSource *source) {
    CompletionInterrupt *self=static_cast<CompletionInterrupt *>(object);
    IOInterruptState state=IOSimpleLockLockDisableInterrupt(self->guard);
    const ThresholdIRQ::Event event=self->online?self->threshold.handle():ThresholdIRQ::None;
    IOSimpleLockUnlockEnableInterrupt(self->guard,state);
    // An unexpected shared source must not create a level-triggered storm.
    // Preserve its status and let the existing bounded timer retain progress.
    if(event==ThresholdIRQ::Foreign)source->disable();
    return event!=ThresholdIRQ::None;
}
void CompletionInterrupt::fired(OSObject *object,IOInterruptEventSource *,int) {
    CompletionInterrupt *self=static_cast<CompletionInterrupt *>(object);
    if(self->online && self->action)self->action(self->target);
}
void CompletionInterrupt::armFence(uint32_t physical,uint32_t logical) {
    if(!guard)return;
    IOInterruptState state=IOSimpleLockLockDisableInterrupt(guard);
    if(online)threshold.armFence(physical,logical);
    IOSimpleLockUnlockEnableInterrupt(guard,state);
}
void CompletionInterrupt::idle() {
    if(!guard)return;
    IOInterruptState state=IOSimpleLockLockDisableInterrupt(guard);
    threshold.idle();IOSimpleLockUnlockEnableInterrupt(guard,state);
}
uint64_t CompletionInterrupt::interrupts() {
    if(!guard)return 0;
    IOInterruptState state=IOSimpleLockLockDisableInterrupt(guard);
    const uint64_t count=threshold.interrupts();IOSimpleLockUnlockEnableInterrupt(guard,state);return count;
}
void CompletionInterrupt::stop() {
    if(guard) {
        IOInterruptState state=IOSimpleLockLockDisableInterrupt(guard);
        online=false;threshold.unbind();IOSimpleLockUnlockEnableInterrupt(guard,state);
    }
    if(source)source->disable();
    if(attached && loop && source)loop->removeEventSource(source);attached=false;
    if(source)source->release();source=0;
    if(nub && controllers && nub->getProperty(gIOInterruptControllersKey)==controllers)
        nub->removeProperty(gIOInterruptControllersKey);
    if(nub && specifiers && nub->getProperty(gIOInterruptSpecifiersKey)==specifiers)
        nub->removeProperty(gIOInterruptSpecifiersKey);
    if(controllers)controllers->release();controllers=0;
    if(specifiers)specifiers->release();specifiers=0;
    nub=0;loop=0;target=0;action=0;registers=0;
}
void CompletionInterrupt::free() {
    stop();if(guard)IOSimpleLockFree(guard);guard=0;OSObject::free();
}
}
