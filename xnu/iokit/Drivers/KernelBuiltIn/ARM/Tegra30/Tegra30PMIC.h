/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef TEGRA30_PMIC_H
#define TEGRA30_PMIC_H
#include <IOKit/IOService.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOLocks.h>
#include "Tegra30DVFSPolicy.h"
class Tegra30GPIO;
class Tegra30PMIC:public IOService {
    OSDeclareDefaultStructors(Tegra30PMIC)
    IOMemoryMap *maps[6];volatile uint32_t *banks[6];
    IOLock *lock;Tegra30GPIO *gpio;
    NexusPMIC::Model model;TegraDVFS::State state;
    bool online,pmReady,claimed,armed,late,lateDelayFault;
    unsigned requested;NexusPMIC::Result lastError;
    unsigned verifiedCoreUV;
    void cleanup();void publish();
    static int finalPowerOff(void *);
public:
    static Tegra30PMIC *copyController();
    virtual bool init(OSDictionary *dictionary=0);
    virtual bool start(IOService *provider);
    virtual void stop(IOService *provider);
    virtual void free();
    virtual IOReturn setPowerState(unsigned long,IOService *);
    virtual IOReturn setAggressiveness(unsigned long,unsigned long);
    virtual void systemWillShutdown(IOOptionBits);
    bool configured() const {return online && model!=NexusPMIC::Unconfigured;}
    unsigned coreVoltageUV() const {return configured()?verifiedCoreUV:0;}
    uint32_t read(unsigned bank,unsigned offset);
    void write(unsigned bank,unsigned offset,uint32_t value);
    void delayUS(unsigned value);
    uint32_t carRead(unsigned offset) {return read(1,offset);}
    void carWrite(unsigned offset,uint32_t value) {write(1,offset,value);}
    uint32_t flowRead(unsigned offset) {return read(4,offset);}
    bool read8(unsigned slave,uint8_t reg,uint8_t &value);
    bool write8(unsigned slave,uint8_t reg,uint8_t value);
};
#endif
