/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef TEGRA30_ATTACHMENT_ABI_H
#define TEGRA30_ATTACHMENT_ABI_H
#include "Tegra30DisplayABI.h"
namespace TegraAttachment {
// Private kernel-owned, single-sample attachments. No IOSurface ID, CPU/GPU
// address or arbitrary pitch is accepted. Color surface validation stays RGBA.
enum { Version=1,AllocateSelector=0x108,ClearSelector=0x109,Depth16=0x81a5,Stencil8=0x8d48 };
struct Allocate {uint32_t version,format,width,height;};
struct Clear {uint32_t version,reserved;uint64_t resource;uint32_t x,y,width,height,value,mask;};
typedef char AllocateBytes[sizeof(Allocate)==16?1:-1];
typedef char ClearBytes[sizeof(Clear)==40?1:-1];
inline bool validate(const Allocate &a) {
    return a.version==Version && (a.format==Depth16 || a.format==Stencil8) &&
        a.width && a.height && a.width<=2048 && a.height<=2048;
}
inline bool layout(const Allocate &a,TegraDisplay::Geometry &out) {
    if(!validate(a))return false;
    const uint32_t element=a.format==Depth16?2U:1U,row=(a.width*element+63U)&~63U;
    TegraDisplay::Geometry g={0,0,a.width,a.height,a.format,element,row,(row*a.height+4095U)&~4095U};
    out=g;return true;
}
inline bool geometry(const TegraDisplay::Geometry &g) {
    Allocate a={Version,g.format,g.width,g.height};TegraDisplay::Geometry expected;
    return layout(a,expected) && !g.addressLow && !g.addressHigh &&
        g.elementBytes==expected.elementBytes && g.row==expected.row && g.bytes==expected.bytes;
}
inline bool validate(const Clear &c) {
    return c.version==Version && !c.reserved && c.resource && c.width && c.height &&
        c.x<2048 && c.y<2048 && c.width<=2048-c.x && c.height<=2048-c.y &&
        c.value<=65535 && c.mask<=65535;
}
// Bounded semantic states, never raw hardware registers. Compare functions
// follow GLES NEVER..ALWAYS (GLenum-200). Operations follow Grate ZERO..DECR_WRAP.
struct StencilFace {uint32_t function,reference,compareMask,writeMask,fail,depthFail,pass;};
struct State {uint32_t depthTest,depthFunction,depthWrite,stencilTest;StencilFace front,back;};
typedef char StateBytes[sizeof(State)==72?1:-1];
inline bool zero(const StencilFace &f) {
    return !f.function && !f.reference && !f.compareMask && !f.writeMask && !f.fail && !f.depthFail && !f.pass;
}
inline bool validate(const StencilFace &f) {
    // All eight S8 write-mask bits are supported. The kernel encodes this
    // semantic byte in e28/e29 bits9..16, independently of compare masks.
    return f.function<=7 && f.reference<=255 && f.compareMask<=255 &&
        f.writeMask<=255 && f.fail<=7 && f.depthFail<=7 && f.pass<=7;
}
inline bool validate(const State &s) {
    return s.depthTest<=1 && s.depthWrite<=1 && s.stencilTest<=1 &&
        (s.depthTest?s.depthFunction<=7:(!s.depthFunction && !s.depthWrite)) &&
        (s.stencilTest?(validate(s.front) && validate(s.back)):(zero(s.front) && zero(s.back)));
}
inline bool zero(const State &s) {
    return !s.depthTest && !s.depthFunction && !s.depthWrite && !s.stencilTest && zero(s.front) && zero(s.back);
}
}
#endif
