/* SPDX-License-Identifier: BSD-2-Clause */
#include "Tegra30GPIO.h"
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <libkern/c++/OSData.h>
static void gpioBarrier() {__asm__ volatile("dsb sy" ::: "memory");}
OSDefineMetaClassAndStructors(Tegra30GPIO,IOService)
Tegra30GPIO *Tegra30GPIO::copyController() {
    OSDictionary *matching=serviceMatching("Tegra30GPIO");if (!matching) return 0;
    IOService *service=waitForMatchingService(matching,5000000000ULL);matching->release();
    Tegra30GPIO *gpio=OSDynamicCast(Tegra30GPIO,service);
    if (service && !gpio) service->release();return gpio;
}
bool Tegra30GPIO::init(OSDictionary *dictionary) {
    mapping=0;registers=0;lock=0;online=false;
    return IOService::init(dictionary);
}
bool Tegra30GPIO::start(IOService *provider) {
    if (!IOService::start(provider)) return false;
    const uint32_t range[]={0x6000d000,0x1000};
    OSData *reg=OSDynamicCast(OSData,provider->getProperty("reg"));
    if (!reg || reg->getLength()!=sizeof(range) || memcmp(reg->getBytesNoCopy(),range,sizeof(range))) return false;
    lock=IOLockAlloc();mapping=provider->mapDeviceMemoryWithIndex(0,kIOMapInhibitCache);
    if (!lock || !mapping || mapping->getLength()<0x1000 || !mapping->getAddress()) return false;
    registers=(volatile uint32_t *)mapping->getAddress();online=true;
    setProperty("GPIOPinCount",NexusGPIO::Pins,32);registerService();
    IOLog("[gpio] Tegra30 controller online\n");return true;
}
void Tegra30GPIO::stop(IOService *provider) {
    if (lock) {IOLockLock(lock);online=false;IOLockUnlock(lock);}IOService::stop(provider);
}
void Tegra30GPIO::free() {
    if (mapping) mapping->release();if (lock) IOLockFree(lock);IOService::free();
}
uint32_t Tegra30GPIO::read32(unsigned offset) {uint32_t value=registers[offset/4];gpioBarrier();return value;}
void Tegra30GPIO::write32(unsigned offset,uint32_t value) {gpioBarrier();registers[offset/4]=value;gpioBarrier();}
bool Tegra30GPIO::claim(const void *owner,const unsigned *pins,unsigned count) {
    if (!lock) return false;IOLockLock(lock);
    bool ok=online && leases.claim(*this,owner,pins,count);IOLockUnlock(lock);return ok;
}
void Tegra30GPIO::releasePins(const void *owner,const unsigned *pins,unsigned count) {
    if (!lock || !registers) return;IOLockLock(lock);leases.release(*this,owner,pins,count);IOLockUnlock(lock);
}
uint32_t Tegra30GPIO::readRegister(unsigned offset) {
    if (!registers || offset>=0x800 || (offset&3) || (offset&0xf0)>0x30) return 0;
    return read32(offset);
}
bool Tegra30GPIO::writeMasked(const void *owner,unsigned offset,uint32_t value) {
    if (!lock) return false;IOLockLock(lock);
    bool ok=online && leases.allows(owner,offset,value);if (ok) write32(offset,value);
    IOLockUnlock(lock);return ok;
}
bool Tegra30GPIO::readInputs(const void *owner,const unsigned *pins,unsigned count,unsigned &levels) {
    levels=0;
    if (!lock || !owner || !pins || !count || count>32) return false;
    IOLockLock(lock);bool ok=online;
    for (unsigned i=0;ok && i<count;++i) {
        unsigned pin=pins[i];
        ok=pin<NexusGPIO::Pins && leases.allows(owner,NexusGPIO::port(pin)+0x80,NexusGPIO::bit(pin)<<8);
        if (ok && (read32(NexusGPIO::port(pin)+0x30)&NexusGPIO::bit(pin))) levels|=1U<<i;
    }
    IOLockUnlock(lock);if (!ok) levels=0;return ok;
}
