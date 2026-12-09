/* SPDX-License-Identifier: BSD-2-Clause
 * Selected by TEGRA30_LCD_IRQ_WAIT in kernel conf/files.
 */
#include "Tegra30LCDIRQWait.h"
#include <kern/thread.h>
#include <kern/sched_prim.h>
#include <libkern/OSAtomic.h>
namespace TegraLCD {
class ThreadWaiter {
    volatile uint32_t *edge;
public:
    explicit ThreadWaiter(volatile uint32_t *value):edge(value){}
    bool prepare(uint64_t deadline) {
        return assert_wait_deadline((event_t)edge,THREAD_UNINT,deadline)==THREAD_WAITING;
    }
    uint32_t sequence() const{return *edge;}
    void cancel(){clear_wait(current_thread(),THREAD_AWAKENED);}
    void block(){thread_block(THREAD_CONTINUE_NULL);}
};
bool awaitVBlankIRQ(volatile uint32_t *edge,uint32_t previous,uint64_t deadline) {
    ThreadWaiter waiter(edge);return waitIRQEdge(waiter,previous,deadline);
}
void signalVBlankIRQ(volatile uint32_t *edge) {
    OSIncrementAtomic((volatile SInt32 *)edge);
    thread_wakeup((event_t)edge);
}
}
