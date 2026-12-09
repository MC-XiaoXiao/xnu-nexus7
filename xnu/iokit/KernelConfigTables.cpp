/* HTC HD2 integration/publication changes: Garysss123, 2026-10-04. Original license notices are preserved. */
/*
 * Copyright (c) 1998-2000 Apple Computer, Inc. All rights reserved.
 *
 * @APPLE_OSREFERENCE_LICENSE_HEADER_START@
 * 
 * This file contains Original Code and/or Modifications of Original Code
 * as defined in and that are subject to the Apple Public Source License
 * Version 2.0 (the 'License'). You may not use this file except in
 * compliance with the License. The rights granted to you under the License
 * may not be used to create, or enable the creation or redistribution of,
 * unlawful or unlicensed copies of an Apple operating system, or to
 * circumvent, violate, or enable the circumvention or violation of, any
 * terms of an Apple operating system software license agreement.
 * 
 * Please obtain a copy of the License at
 * http://www.opensource.apple.com/apsl/ and read it before using this file.
 * 
 * The Original Code and all software distributed under the License are
 * distributed on an 'AS IS' basis, WITHOUT WARRANTY OF ANY KIND, EITHER
 * EXPRESS OR IMPLIED, AND APPLE HEREBY DISCLAIMS ALL SUCH WARRANTIES,
 * INCLUDING WITHOUT LIMITATION, ANY WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE, QUIET ENJOYMENT OR NON-INFRINGEMENT.
 * Please see the License for the specific language governing rights and
 * limitations under the License.
 * 
 * @APPLE_OSREFERENCE_LICENSE_HEADER_END@
 */
/*
 * NOTICE: This file was modified by SPARTA, Inc. in 2005 to introduce
 * support for mandatory and extensible security protections.  This notice
 * is included in support of clause 2.2 (b) of the Apple Public License,
 * Version 2.0.
 */

const char * gIOKernelConfigTables =
"("
"   {"
"     'IOClass'         = IOPanicPlatform;"
"     'IOProviderClass' = IOPlatformExpertDevice;"
"     'IOProbeScore'    = 0:32;"
"   },"
#ifdef __arm__
"   {"
"     'IOClass'         = AppleARMPE;"
#ifdef BOARD_CONFIG_QSD8250_LEO
"     'IONameMatch'     = 'qsd8250,htcleo';"
#elif defined(BOARD_CONFIG_TEGRA30_NEXUS7)
/* Tegra MMIO/interrupt setup lives in pe_tegra30; reuse the DT platform
 * expert to publish the CPU and arm-io nubs without changing DT identity. */
"     'IONameMatch'     = 'nvidia,tegra30';"
#else
"     'IONameMatch'     = 'AppleARM';"
#endif
"     'IOProviderClass' = IOPlatformExpertDevice;"
"     'IOProbeScore'    = 1:32;"
"   },"
"   {"
"     'IOClass'         = AppleARMIO;"
"     'IONameMatch'     = arm-io;"
"     'IOProviderClass' = IOPlatformDevice;"
"     'IOProbeScore'    = 1:32;"
"   },"
"   {"
#if defined(TEGRA30_CPU)
"     'IOClass'         = Tegra30CPU;"
#else
"     'IOClass'         = AppleARMCPU;"
#endif
"     'IONameMatch'     = cpu;"
"     'IOProviderClass' = IOPlatformDevice;"
"     'IOProbeScore'    = 1:32;"
"   },"
"   {"
"       'IOClass'           = AppleARMCFIFlashController;"
"       'IOProviderClass'   = AppleARMIODevice;"
"       'IONameMatch'       = 'nor-flash,cfi';"
"   },"
"   {"
"       'IOClass'           = AppleARMCHRPNVRAM;"
"       'IOProviderClass'   = AppleARMIODevice;"
"       'IONameMatch'       = 'nvram,chrp';"
"   },"
"  	{"
"  		'IOClass'           = AppleARMSoftIICController;"
"  		'IOProviderClass'   = AppleARMIODevice;"
"  		'IONameMatch'       = 'iic,soft';"
"  		'IOProbeScore'      = 100:32;"
" 	},"
"  	{"
"  	   'IOClass'           = AppleARMNMI;"
"  	   'IOProviderClass'   = AppleARMIODevice;"
"  	   'IONameMatch'       = 'programmer-switch';"
"  	}"
#if defined(TEGRA30_USERLAND)
",{ 'IOClass' = Nexus7PowerProfile; 'IOProviderClass' = IOPMrootDomain; }"
",{ 'IOClass' = AppleKeyStore; 'IOProviderClass' = IOResources;"
"   'IOResourceMatch' = IOBSD; 'IOMatchCategory' = AppleKeyStore; }"
",{ 'IOClass' = AppleMobileFileIntegrity; 'IOProviderClass' = IOResources;"
"   'IOResourceMatch' = IOBSD; 'IOMatchCategory' = AppleMobileFileIntegrity; }"
#endif
#if defined(TEGRA30_WATCHDOG)
",{ 'IOClass' = Tegra30Watchdog; 'IOProviderClass' = AppleARMIODevice;"
"   'IONameMatch' = 'nvidia,tegra30-watchdog'; }"
#endif
#if defined(TEGRA30_POWER)
",{ 'IOClass' = Tegra30Clock; 'IOProviderClass' = AppleARMIODevice;"
"   'IONameMatch' = 'nvidia,tegra30-car'; }"
",{ 'IOClass' = Tegra30PowerManagement; 'IOProviderClass' = AppleARMIODevice;"
"   'IONameMatch' = 'nvidia,tegra30-pmc'; }"
#endif
#if defined(TEGRA30_GPIO)
",{ 'IOClass' = Tegra30GPIO; 'IOProviderClass' = AppleARMIODevice;"
"   'IONameMatch' = 'nvidia,tegra30-gpio'; }"
#endif
#if defined(TEGRA30_PMIC) && defined(TEGRA30_I2C5) && defined(TEGRA30_GPIO)
",{ 'IOClass' = Tegra30PMIC; 'IOProviderClass' = AppleARMIODevice;"
"   'IONameMatch' = 'nvidia,tegra30-grouper-pmic'; }"
#endif
#if defined(TEGRA30_AUDIO) && defined(IOAUDIO2_FAMILY) && defined(TEGRA30_I2C5) && defined(TEGRA30_GPIO)
",{ 'IOClass' = Tegra30Audio; 'IOProviderClass' = AppleARMIODevice;"
"   'IONameMatch' = 'nvidia,tegra30-grouper-audio'; }"
#endif
#if defined(TEGRA30_BATTERY) && defined(TEGRA30_I2C5) && defined(TEGRA30_GPIO)
",{ 'IOClass' = Tegra30Battery; 'IOProviderClass' = AppleARMIODevice;"
"   'IONameMatch' = 'nvidia,tegra30-grouper-battery'; }"
#endif
#if defined(TEGRA30_INTERRUPTS)
",{ 'IOClass' = Tegra30InterruptController; 'IOProviderClass' = AppleARMIODevice;"
"   'IONameMatch' = 'arm,cortex-a9-gic'; }"
#endif
#if defined(TEGRA30_LCD)
#if defined(MOBILE_FRAMEBUFFER)
",{ 'IOClass' = Tegra30CLCDFramebuffer; 'IOProviderClass' = Tegra30LCD; 'IOProbeScore' = 100:32; }"
#endif
",{ 'IOClass' = Tegra30LCD; 'IOProviderClass' = AppleARMIODevice;"
"   'IONameMatch' = 'nvidia,tegra30-lcd'; }"
#endif
#if defined(TEGRA30_USB)
",{ 'IOClass' = Tegra30USB; 'IOProviderClass' = AppleARMIODevice;"
"   'IONameMatch' = 'nvidia,tegra30-usb-device'; }"
#endif
#if defined(TEGRA30_TOUCH) && defined(APPLE_HID_TOUCH)
",{ 'IOClass' = Tegra30Touch; 'IOProviderClass' = AppleARMIODevice;"
"   'IONameMatch' = 'nvidia,tegra30-elan-touch'; }"
#endif
#if defined(TEGRA30_BUTTONS) && defined(APPLE_HID_TOUCH) && defined(TEGRA30_GPIO)
",{ 'IOClass' = Tegra30Buttons; 'IOProviderClass' = Tegra30GPIO;"
"   'IOMatchCategory' = Tegra30Buttons; }"
#endif
#if defined(TEGRA30_GYRO) && defined(APPLE_HID_TOUCH) && defined(TEGRA30_GPIO)
",{ 'IOClass' = Tegra30Gyro; 'IOProviderClass' = Tegra30GPIO;"
"   'IOMatchCategory' = Tegra30Gyro; }"
#endif
#if defined(TEGRA30_SDIO) && defined(SDIO_FAMILY)
",{ 'IOClass' = Tegra30SDIO; 'IOProviderClass' = AppleARMIODevice;"
"   'IONameMatch' = 'nvidia,tegra30-sdio'; }"
#endif
#if defined(TEGRA30_EMMC)
",{ 'IOClass' = Tegra30EMMC; 'IOProviderClass' = AppleARMIODevice;"
"   'IONameMatch' = 'nvidia,tegra30-sdmmc4-emmc'; }"
",{ 'IOClass' = IOBlockStorageDriver; 'IOProviderClass' = IOBlockStorageDevice; }"
",{ 'IOClass' = IOMediaBSDClient; 'IOProviderClass' = IOMedia;"
"   'IOMatchCategory' = IOMediaBSDClient; 'IOResourceMatch' = IOBSD; }"
",{ 'IOClass' = IOFDiskPartitionScheme; 'IOProviderClass' = IOMedia;"
"   'IOMatchCategory' = IOStorage; 'IOProbeScore' = 3000:32;"
"   'IOPropertyMatch' = { 'Whole' = .true.; }; 'Content Mask' = 'FDisk_partition_scheme';"
"   'Content Table' = { '0x83' = Linux; '0xAF' = 'Apple_HFS'; }; }"
#endif
#endif
#if defined(BOARD_CONFIG_QSD8250_LEO)
"," 
"   {"
"     'IOClass'         = IONetworkStack;"
"     'IOProviderClass' = IOResources;"
"     'IOResourceMatch' = IOBSD;"
"     'IOMatchCategory' = IONetworkStack;"
"   }"
#endif
#if defined(BRCM_SDIO) && defined(IO80211_FAMILY) && defined(SDIO_FAMILY)
",{ 'IOClass' = BrcmSDIOWLAN; 'IOProviderClass' = IOSDIOHostController; }"
#endif
#if defined(IONETWORKING_FAMILY)
",{ 'IOClass' = IONetworkStack; 'IOProviderClass' = IOResources;"
"   'IOResourceMatch' = IOBSD; 'IOMatchCategory' = IONetworkStack; }"
#endif
")"
;


/* This stuff is no longer used at all but was exported in prior
 * releases, so we'll keep them around for PPC/i386 only.
 * See libkern's OSKext.cpp for other symbols, which have been moved
 * there for sanity.
 */
#if __i386__
const char * gIOKernelKmods = "";
#endif /* __i386__ */
