/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef TEGRA30_GRAPHICS_INTERRUPT_H
#define TEGRA30_GRAPHICS_INTERRUPT_H
#include <libkern/c++/OSObject.h>
#include <IOKit/IOLib.h>
#include "Tegra30Host1xInterrupt.h"
class IOService;
class IOWorkLoop;
class IOInterruptEventSource;
class IOFilterInterruptEventSource;
class OSArray;
namespace TegraHost1x {
class CompletionInterrupt : public OSObject {
    OSDeclareDefaultStructors(CompletionInterrupt)
    IOService *nub;
    IOWorkLoop *loop;
    IOFilterInterruptEventSource *source;
    IOSimpleLock *guard;
    OSArray *controllers,*specifiers;
    OSObject *target;
    void (*action)(OSObject *);
    volatile uint8_t *registers;
    bool attached,online;
    ThresholdIRQ threshold;
    static uint32_t read(void *,uint32_t);
    static void write(void *,uint32_t,uint32_t);
    static void barrier(void *);
    static bool filter(OSObject *,IOFilterInterruptEventSource *);
    static void fired(OSObject *,IOInterruptEventSource *,int);
    bool start(IOService *,IOWorkLoop *,volatile uint8_t *,uint32_t,uint32_t,OSObject *,void (*)(OSObject *));
public:
    virtual bool init();
    virtual void free();
    static CompletionInterrupt *create(IOService *,IOWorkLoop *,volatile uint8_t *,uint32_t,uint32_t,
                                       OSObject *,void (*)(OSObject *));
    void armFence(uint32_t physical,uint32_t logical);
    void idle();
    void stop();
    uint64_t interrupts();
};
}
#endif
