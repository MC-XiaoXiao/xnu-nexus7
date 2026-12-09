/* SPDX-License-Identifier: BSD-2-Clause
 * host1x01 threshold register facts: NVIDIA's Linux v6.1 intr_hw.c and
 * hw_host1x01_sync.h. Operations below touch only the reserved syncpoint.
 */
#ifndef TEGRA30_HOST1X_INTERRUPT_H
#define TEGRA30_HOST1X_INTERRUPT_H
#include <stdint.h>
namespace TegraHost1x {
class ThresholdIRQ {
public:
    enum { Status=0x3040,Disable=0x3060,Enable=0x3068,Threshold=0x3500 };
    struct Operations {
        void *context;
        uint32_t (*read)(void *,uint32_t);
        void (*write)(void *,uint32_t,uint32_t);
        void (*barrier)(void *);
    };
    enum Event { None,Complete,Foreign };
private:
    Operations io;
    uint32_t id,cookie;
    bool bound,seen,failed;
    uint64_t delivered;
    void mask() {
        io.write(io.context,Disable,1U<<id);
        io.write(io.context,Status,1U<<id);
        io.barrier(io.context);
    }
public:
    ThresholdIRQ():id(0),cookie(0),bound(false),seen(false),failed(false),delivered(0) {
        Operations empty={};io=empty;
    }
    bool bind(const Operations &ops,uint32_t owned) {
        if(bound || owned>=32 || owned==26 || !ops.read || !ops.write || !ops.barrier)return false;
        // The shared physical IRQ has no other registered consumer here.
        // Preserve a foreign pending source and retain polling instead.
        if(ops.read(ops.context,Status)&~(1U<<owned))return false;
        io=ops;id=owned;bound=true;seen=failed=false;mask();return true;
    }
    bool armFence(uint32_t physical,uint32_t logical) {
        if(!bound || failed)return false;
        // OP_DONE can precede the final FIFO drain. Never re-enable the same
        // already-satisfied threshold repeatedly while drain is pending.
        if(seen && cookie==logical)return true;
        mask();io.write(io.context,Threshold+4*id,physical);
        cookie=logical;seen=true;io.barrier(io.context);
        io.write(io.context,Enable,1U<<id);io.barrier(io.context);return true;
    }
    Event handle() {
        if(!bound || failed)return None;
        const uint32_t status=io.read(io.context,Status);
        if(status&~(1U<<id)){failed=true;mask();return Foreign;}
        if(!(status&(1U<<id)))return None;
        mask();++delivered;return Complete;
    }
    void idle(){if(bound)mask();}
    void unbind(){if(bound)mask();bound=false;seen=false;}
    bool healthy() const {return bound && !failed;}
    uint64_t interrupts() const {return delivered;}
};
}
#endif
