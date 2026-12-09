//
//  AppleARMCPU.cpp
//  AppleARMPlatform
//
//  Created by rms on 5/22/13.
//  Copyright (c) 2013 rms. All rights reserved.
//

#include "AppleARMCPU.h"
#include <kern/clock.h>
#include <pexpert/pexpert.h>

#if defined(BOARD_CONFIG_TEGRA30_NEXUS7)
#include <arm/mp.h>
extern "C" int get_preemption_level(void);

static void nexus7DelayProbe()
{
    int probe=0;
    if (!PE_parse_boot_argn("nexus7_delay_probe",&probe,sizeof(probe)) || !probe) return;
    uint64_t below,edge,above;
    (nanoseconds_to_absolutetime)(11999,&below);
    (nanoseconds_to_absolutetime)(12000,&edge);
    (nanoseconds_to_absolutetime)(12001,&above);
    bool policy=ml_delay_should_spin(below) && !ml_delay_should_spin(edge) &&
                !ml_delay_should_spin(above);
    unsigned preemption=get_preemption_level();
    bool interrupts=ml_get_interrupts_enabled();
    uint64_t minimum=~0ULL,maximum=0;
    bool deadlines=true;
    for (unsigned i=0;i<32;++i) {
        uint64_t begin=mach_absolute_time(),ns;
        IODelay(1);
        (absolutetime_to_nanoseconds)(mach_absolute_time()-begin,&ns);
        if (ns<1000) deadlines=false;
        if (ns<minimum) minimum=ns;
        if (ns>maximum) maximum=ns;
    }
    uint64_t begin=mach_absolute_time(),long_ns;
    IODelay(100); // At normal preemption/IRQ state this takes the scheduler path.
    (absolutetime_to_nanoseconds)(mach_absolute_time()-begin,&long_ns);
    IOLog("[delay-probe] threshold-ns=12000 policy=%u preemption=%u interrupts=%u short-min-ns=%llu short-max-ns=%llu long-ns=%llu deadlines=%u\n",
          policy,preemption,interrupts,minimum,maximum,long_ns,deadlines && long_ns>=100000);
}
#endif

#define super IOCPU
OSDefineMetaClassAndStructors(AppleARMCPU, IOCPU);

bool AppleARMCPU::init(OSDictionary * propTable)
{
    if (!super::init(propTable)) {
        panic("IOCPU failed to initialize");
    }
    return true;
}

void AppleARMCPU::ipiHandler(void *refCon, IOService * nub, int source)
{
    if (ipi_handler)
        ipi_handler();
    return;
}

bool AppleARMCPU::start(IOService * provider)
{
    IOLog("AppleARMCPU::start: Starting ARM CPU IOKit provider...\n");

    if (!super::start(provider)) {
        panic("Failed to start super IOCPU provider");
    }

    gIC = new AppleARMGrandCentral;
    if (!gIC) {
        panic("Failed to alloc class for dumb interrupt controller, we suck hard");
    }

#if defined(BOARD_CONFIG_TEGRA30_NEXUS7)
    /* Only registered Mach CPUs have an interrupt delivery path. The DT
     * topology limit is published by Tegra30CPU before this UP controller. */
    if (gIC->initCPUInterruptController(real_ncpus) != kIOReturnSuccess || !gIC->attach(this))
        panic("Tegra30 CPU interrupt-controller initialization failed");
#elif defined(BOARD_CONFIG_QSD8250_LEO)
    if (gIC->initCPUInterruptController(1) != kIOReturnSuccess || !gIC->attach(this))
        panic("Leo CPU interrupt-controller initialization failed");
#else
    gIC->initCPUInterruptController(1);
    gIC->attach(this);
#endif
    gIC->registerCPUInterruptController();

    setCPUState(kIOCPUStateUninitalized);

#if !defined(BOARD_CONFIG_QSD8250_LEO) && !defined(BOARD_CONFIG_TEGRA30_NEXUS7)
    initCPU(true);
    registerService();
#endif


#if defined(BOARD_CONFIG_QSD8250_LEO) || defined(BOARD_CONFIG_TEGRA30_NEXUS7)
    machProcessor = PROCESSOR_NULL;
    ipi_handler = NULL;
    kern_return_t result = ml_processor_register((cpu_id_t)this,
                                                 &machProcessor, &ipi_handler);
    if (result != KERN_SUCCESS || machProcessor == PROCESSOR_NULL)
        panic("Leo boot CPU Mach binding failed: %d", result);
#if defined(BOARD_CONFIG_TEGRA30_NEXUS7)
    /* iOS 6 N41 cpuIdleInit supplies 0x2ee0 ns. This is a compatibility
     * policy, not a measurement of Tegra30 WFI exit latency. */
    ml_init_delay_spin_threshold(12000);
#endif
    /* The actual ARM master path calls cpu_machine_init -> this->initCPU once.
     * That installs the CPU-line framework handler, not RealView MMIO. */
    result = processor_start(machProcessor);
    if (result != KERN_SUCCESS || getCPUState() != kIOCPUStateRunning)
        panic("Leo boot CPU initialization failed: %d", result);
#if defined(BOARD_CONFIG_TEGRA30_NEXUS7)
    nexus7DelayProbe();
#endif
    registerService();
#else
    ml_processor_info_t info;
    info.cpu_id = this;
    info.boot_cpu = 1;
    info.l2cr_value = 0;
    info.start_paddr = 0x100;
    info.supports_nap = 0;
    info.time_base_enable = NULL;

    kern_return_t result = ml_processor_register(&info, &machProcessor, &ipi_handler);
    assert(result == KERN_SUCCESS);
    IOLog("AppleARMCPU::start: registered processor with Mach subsystem.\n");
    processor_start(machProcessor);  
#endif
  

    return true;
}

void AppleARMCPU::initCPU(bool boot)
{
    IOLog("AppleARMCPU::initCPU(%p): we are here to serve!\n", this);
    if (gIC) {
        gIC->enableCPUInterrupt(this);
    }
    setCPUState(kIOCPUStateRunning);
}

void AppleARMCPU::quiesceCPU(void)
{
    return;
}

kern_return_t AppleARMCPU::startCPU(vm_offset_t start_paddr, vm_offset_t parg_addr)
{
    return KERN_FAILURE;
}

void AppleARMCPU::haltCPU(void)
{
    return;
}

const OSSymbol *AppleARMCPU::getCPUName(void)
{
    return OSSymbol::withCStringNoCopy("Primary0");
}

/*
 * I AM THOR. THOR HUNGRY, THOR WANT EAT
 */
#undef super
#define super IOCPUInterruptController
OSDefineMetaClassAndStructors(AppleARMGrandCentral, IOCPUInterruptController);

IOReturn AppleARMGrandCentral::handleInterrupt(void *refCon, IOService * nub, int source)
{
    PE_LOG("Attempting to dispatch an interrupt! (%p, %p, %d)\n", refCon, nub, source);
    return super::handleInterrupt(refCon, nub, source);
}
