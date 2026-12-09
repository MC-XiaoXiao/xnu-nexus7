/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef TEGRA30_LCD_IRQ_WAIT_H
#define TEGRA30_LCD_IRQ_WAIT_H
#include <stdint.h>
namespace TegraLCD {
// Register the wait before checking the edge: an IRQ before block() must
// remain a wakeup, rather than costing another display period.
template<class Waiter> bool waitIRQEdge(Waiter &w,uint32_t previous,uint64_t deadline) {
    if(!w.prepare(deadline))return w.sequence()!=previous;
    if(w.sequence()!=previous)w.cancel();
    else w.block();
    return w.sequence()!=previous;
}
bool awaitVBlankIRQ(volatile uint32_t *,uint32_t,uint64_t);
void signalVBlankIRQ(volatile uint32_t *);
}
#endif
