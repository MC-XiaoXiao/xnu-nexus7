//
//  AppleARMPE.cpp
//  AppleARMPlatform
//
//  Created by rms on 5/21/13.
//  Copyright (c) 2013 rms. All rights reserved.
//

#include "AppleARMPE.h"
#include <kern/debug.h>
#include <pexpert/device_tree.h>

#define HIGH_SCORE  100000
#define super IOPlatformExpert

OSDefineMetaClassAndStructors(AppleARMPE, IODTPlatformExpert);

bool AppleARMPE::init(OSDictionary * propTable)
{
    if (!super::init(propTable)) {
        panic("IOPlatformExpert failed to initialize");
    }
    return true;
}

extern const IORegistryPlane *gIODTPlane;
#if defined(BOARD_CONFIG_TEGRA30_NEXUS7)
extern void tegra30_register_display(IOService *platform);
#if defined(TEGRA30_GRAPHICS)
extern void tegra30_register_graphics(IOService *platform);
#endif
#endif
#if defined(BOARD_CONFIG_QSD8250_LEO)
extern void ios7leo_register_sd(IOService *platform);
extern void ios7leo_register_display(IOService *platform);
extern void ios7leo_prepare_root_file();
extern void ios7leo_register_hid_touch(IOService *platform);
extern "C" void ios7leo_prepare_log_reader(void);
#endif
#if BOARD_CONFIG_ARMPBA8
extern void ios7lab_register_display(IOService *platform);
extern void ios7lab_register_hid_touch(IOService *platform);
extern void ios7lab_register_sd(IOService *platform);
#endif

void AppleARMPE::registerNVRAMController(IONVRAMController * caller)
{
    publishResource("IONVRAM");
}

bool AppleARMPE::start(IOService * provider)
{
    DTEntry entry;
    char *dtype;
    unsigned int size;

    IOLog("AppleARMPE::start: Welcome to the NeXT generation.\n");

    if (!super::start(provider)) {
        panic("IOPlatformExpert failed to start");
    }

    removeProperty(kIOPlatformMapperPresentKey);
    assert(IOService::getPlatform() == this);

    registerService();

    /*
     * Let these time out to let everything else initialize right. 
     */
#if 0
    publishResource("IONVRAM");
    publishResource("IORTC");
#endif

    OSData *        prop;
    bool        ok = false;

    prop = (OSData *) getProvider()->getProperty( gIODTModelKey );
    ok = (0 != prop);

    if( ok )
        populate_model_name((char *) prop->getBytesNoCopy());
    else
        populate_model_name("Power Macintosh");

#if defined(BOARD_CONFIG_TEGRA30_NEXUS7)
    tegra30_register_display(this);
#if defined(TEGRA30_GRAPHICS)
    int graphics=1;
    PE_parse_boot_argn("n7g",&graphics,sizeof(graphics));
    if (graphics) tegra30_register_graphics(this);
#endif
#endif
#if BOARD_CONFIG_ARMPBA8
    ios7lab_register_display(this);
    ios7lab_register_hid_touch(this);
    ios7lab_register_sd(this);
#endif
#if defined(BOARD_CONFIG_QSD8250_LEO)
    ios7leo_register_display(this);
    ios7leo_prepare_root_file();
    ios7leo_prepare_log_reader(); /* optional owned logger before rawmedia publication */
    ios7leo_register_sd(this);
    ios7leo_register_hid_touch(this);
#endif
    return true;
}

const char *AppleARMPE::deleteList(void)
{
    return "";
}

const char *AppleARMPE::excludeList(void)
{
    return ("'chosen', 'memory', 'options', 'aliases'");
}

IOService *AppleARMPE::probe(IOService * provider, SInt32 * score)
{
    return this;
}

bool AppleARMPE::getMachineName(char *name, int maxLength)
{
    OSData *        prop;
    bool        ok = false;

    maxLength--;
    prop = (OSData *) getProvider()->getProperty( gIODTModelKey );
    ok = (0 != prop);

    if( ok )
        strlcpy( name, (const char *) prop->getBytesNoCopy(), maxLength );
    else 
        strlcpy( name, "Power Macintosh", maxLength );
    
    return(true);
}

/* IOCPUSleepKernel must stop all secondaries from the boot CPU. The generic
 * platform implementation does not bind its caller, which can run on CPU1. */
#if defined(BOARD_CONFIG_TEGRA30_NEXUS7)
extern "C" {
#include <kern/processor.h>
#include <kern/thread.h>
#include <kern/sched_prim.h>
/* IOKit is built without MACH_KERNEL_PRIVATE, which hides these declarations. */
extern processor_t master_processor;
extern processor_t thread_bind(processor_t processor);
}
#endif
void AppleARMPE::sleepKernel(void)
{
#if defined(BOARD_CONFIG_TEGRA30_NEXUS7)
    processor_t previous=thread_bind(master_processor);
    thread_block(THREAD_CONTINUE_NULL);
    IOCPUSleepKernel();
    thread_bind(previous);
#else
    IODTPlatformExpert::sleepKernel();
#endif
}
