/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef TEGRA30_GLD_PIXEL_FORMAT_H
#define TEGRA30_GLD_PIXEL_FORMAT_H
#include <stdint.h>
namespace TegraGLDPixelFormat {
// Original gpumChoosePixelFormat/gliChoosePixelFormat linked-list ABI.
// All fields are ARM32 words, including next. This backend returns one node.
struct Format {
    uint32_t next,renderer,flags,bufferModes,colorModes,accumModes;
    uint32_t depthModes,stencilModes,auxBuffers,sampleModes,sampling,options,mask;
};
typedef char FormatSize[sizeof(Format)==0x34?1:-1];
enum { BadAttribute=10000,BadValue=10008,MaxAttributeWords=49 };
// Narrow 10B329 attribute parser for the implemented 32-bit color target.
// Success with matched=false means a well-formed but unavailable format.
// Unknown attributes or negative sizes return native errors. On errors,
// output and matched remain unchanged. Caller supplies a terminated list.
int select(uint32_t mask,uint32_t renderer,const int32_t *attributes,
           Format &output,bool &matched);
}
#endif
