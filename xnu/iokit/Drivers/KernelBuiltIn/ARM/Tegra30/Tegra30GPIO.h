/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef TEGRA30_GPIO_H
#define TEGRA30_GPIO_H
#include <IOKit/IOService.h>
#include <IOKit/IOLocks.h>
#include "Tegra30GPIOHardware.h"
class Tegra30GPIO : public IOService {
    OSDeclareDefaultStructors(Tegra30GPIO)
    IOMemoryMap *mapping;volatile uint32_t *registers;IOLock *lock;
    NexusGPIO::Leases leases;bool online;
public:
    static Tegra30GPIO *copyController();
    virtual bool init(OSDictionary *dictionary=0);
    virtual bool start(IOService *provider);
    virtual void stop(IOService *provider);
    virtual void free();
    bool claim(const void *owner,const unsigned *pins,unsigned count);
    void releasePins(const void *owner,const unsigned *pins,unsigned count);
    uint32_t readRegister(unsigned offset);
    bool readInputs(const void *owner,const unsigned *pins,unsigned count,unsigned &levels);
    bool writeMasked(const void *owner,unsigned offset,uint32_t value);
private:
    friend class NexusGPIO::Leases;
    // Accessors used by the ownership implementation, while holding lock.
    uint32_t read32(unsigned offset);
    void write32(unsigned offset,uint32_t value);
};
#endif
