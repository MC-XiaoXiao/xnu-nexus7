/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef NATIVE_GRAPHICS_IDENTITY_H
#define NATIVE_GRAPHICS_IDENTITY_H
#include <stdint.h>
namespace NativeGraphicsIdentity {
// EAGL's scalar and framebuffer swap notifications share selector0x2c1.
// Those providers publish separate opaque identities. Our tokens must remain
// disjoint without exposing kernel addresses or device-specific constants.
enum { Display=0x01000000U,SurfaceAccelerator=0x02000000U,InstanceMask=0x00ffffffU };
inline uint32_t token(uint32_t kind,uint32_t instance) {
    return (kind==Display || kind==SurfaceAccelerator) && instance && instance<=InstanceMask?
        kind|instance:0;
}
}
#endif
