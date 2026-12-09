/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef PEXPERT_TEGRA30_IRQ_H
#define PEXPERT_TEGRA30_IRQ_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
/* Absolute GIC IDs. SGIs/PPIs and TIMER1 remain owned by pexpert. */
enum { Tegra30FirstDeviceIRQ = 33, Tegra30IRQCount = 192 };
typedef void (*tegra30_io_irq_handler)(void *target, unsigned irq);
int tegra30_install_io_irq_handler(void *target, tegra30_io_irq_handler handler);
void tegra30_remove_io_irq_handler(void *target);
int tegra30_configure_io_irq(unsigned irq, int enable);
#ifdef __cplusplus
}
#endif
#endif
