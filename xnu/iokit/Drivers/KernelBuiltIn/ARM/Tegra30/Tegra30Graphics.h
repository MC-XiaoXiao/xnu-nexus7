/* SPDX-License-Identifier: BSD-2-Clause
 * Apple device-user-client frontend for the Tegra30 hardware provider.
 * The provider must establish GR3D/host1x ownership before publishing a service.
 */
#ifndef TEGRA30_GRAPHICS_H
#define TEGRA30_GRAPHICS_H
#include <IOKit/IOService.h>
#include "Tegra30GraphicsABI.h"
class IOMemoryDescriptor;
struct IOExternalMethodArguments;
class Tegra30SurfaceAcceleratorClient;
class IOAcceleratorES : public IOService {
    OSDeclareAbstractStructors(IOAcceleratorES)
    IOLock *sessionLock;
    Tegra30SurfaceAcceleratorClient *surfaceClients;
    friend class Tegra30SurfaceAcceleratorClient;
    friend IOReturn tegra30_signal_surface_condition(IOAcceleratorES *,task_t,uint32_t,uint32_t,uint32_t);
public:
    virtual bool init(OSDictionary *properties=0);
    virtual void free();
    IOLock *graphicsSessionLock() const { return sessionLock; }
    // Each answer belongs to the calling task's hardware completion domain.
    // Readiness cannot be supplied by a CPU renderer or a dispatch-table stub.
    virtual bool acceleratorReady() const=0;
    virtual uint32_t completedCounter(task_t owner)=0;
    virtual IOReturn deviceConfiguration(task_t owner,uint64_t output[5])=0;
    // DeviceInfo and context resource replies must agree on this stride.
    virtual uint32_t resourcePrivateBytes(task_t owner) const=0;
    // A session owns resources and its completion domain. Only the concrete
    // backend knows resource/fence layouts; the frontend never maps dummy pages.
    virtual IOReturn openGraphicsSession(task_t owner,uint32_t type,void **session)=0;
    // Stop/drain outstanding DMA before freeing session-owned GPU buffers.
    // Calls hold graphicsSessionLock; backend must not call the frontend back.
    virtual void closeGraphicsSession(void *session)=0;
    virtual IOReturn connectGraphicsSession(void *context,void *shared)=0;
    // Success transfers one retained descriptor to IOUserClient's mapping list.
    virtual IOReturn graphicsMemory(void *session,uint32_t type,
        IOOptionBits *options,IOMemoryDescriptor **memory)=0;
    virtual IOReturn graphicsMethod(void *session,uint32_t selector,
        IOExternalMethodArguments *arguments)=0;
    virtual IOReturn newUserClient(task_t,void *,UInt32,OSDictionary *,IOUserClient **);
};

// Concrete Tegra30 service. It owns the MMIO mappings and is the only object
// allowed to publish IOAcceleratorES. Resource import and packet submission
// remain backend work; this class refuses those operations until ownership is
// established by the hardware bring-up path.
void tegra30_register_graphics(IOService *platform);
bool tegra30_register_surface_accelerator(IOAcceleratorES *accelerator);
// Caller holds graphicsSessionLock. Signal only a task-owned native waiting
// token; the native client later drains prior GPU work before copying pixels.
IOReturn tegra30_signal_surface_condition(IOAcceleratorES *,task_t,uint32_t acceleratorID,
                                         uint32_t condition,uint32_t layer);
IOReturn tegra30_signal_graphics_notification(IOAcceleratorES *,task_t,uint32_t identity,
                                             uint32_t transaction,uint32_t layer);
#endif
