/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef TEGRA30_DATA_BUFFERS_H
#define TEGRA30_DATA_BUFFERS_H
#include "Tegra30GraphicsABI.h"
#include <IOKit/IOLib.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
namespace TegraDataBuffers {
enum { MaxBuffers=64, BudgetBytes=16*1024*1024 };
// Caller holds provider session lock. These are Apple transport allocations;
// they cannot be used as GPU resources until explicit pin/import is attached.
// Identity and lifetime live here, never in writable user metadata.
class Pool {
    struct Buffer {
        uint32_t id,bytes;
        IOBufferMemoryDescriptor *data,*sysmem,*shared;
        IOMemoryMap *dataMap,*sysMap,*sharedMap;
        uint32_t leases;bool releaseRequested;
    };
    Buffer buffers[MaxBuffers];uint32_t nextID,allocated;
    Pool(const Pool &);Pool &operator=(const Pool &);
    static void dispose(Buffer &);
public:
    Pool();~Pool();
    IOReturn create(task_t,const TegraGraphics::RequestDataBuffer &,TegraGraphics::DataBufferRecord &);
    IOReturn release(uint64_t id);
    // Kernel-only lease returns borrowed backing under the provider lock;
    // pin/import must retain it independently. No writable metadata controls
    // these counts. Acquiring after a finalizer release request is forbidden.
    IOReturn lease(uint64_t id,IOBufferMemoryDescriptor **data,uint32_t *bytes);
    // Only after proven fence drain/reset AND revocation of this GPU use.
    // Each successful lease requires one retire. Releases are deferred until
    // the last lease retires. Timeout never authorizes this call.
    IOReturn retire(uint64_t id);
};
}
#endif
