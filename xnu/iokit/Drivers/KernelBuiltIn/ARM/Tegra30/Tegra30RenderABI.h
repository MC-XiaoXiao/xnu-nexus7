/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef TEGRA30_RENDER_ABI_H
#define TEGRA30_RENDER_ABI_H
#include <stdint.h>
#include "Tegra30DisplayABI.h"
#include "Tegra30AttachmentABI.h"
namespace TegraRender {
// Tegra GLD's private operation on Apple's GLContext user-client, NOT Apple's
// selector2 data-buffer stream. Resource identities stay opaque. No user
// address, GPU address, host1x packet or syncpoint can be supplied. Selectors
// 0x100..0x104 accept only image operations; 0x105 accepts bounded backend
// shader snapshots and attributes, independently verified by the kernel.
// Transpose exchanges source U/V, then FlipX/FlipY reflect the sampled axes.
// These transformations apply to both whole-image SourceOver inputs.
// OpaqueTargetAlpha keeps source alpha for blending, then stores alpha1;
// it also applies to ImageQuad, whose geometry supplies any orientation.
enum { SubmitFrameSelector=0x100, Version=1, Copy=1, SourceOver=2,
       LinearFilter=1, FlipY=2, OpaqueTargetAlpha=4,FlipX=8,Transpose=16,
       WholeImageFlags=LinearFilter|FlipY|OpaqueTargetAlpha|FlipX|Transpose };
enum { ImportSurfaceSelector=0x101,SubmitResourceFrameSelector=0x102,SubmitImageQuadSelector=0x103,
       SubmitImageCompositeSelector=0x104,SubmitProgramSelector=0x105,
       SurfaceBarrierSelector=0x106,SignalGraphicsNotificationSelector=0x107,
       SubmitProgramBatchSelector=0x10a,EnqueueProgramSelector=0x10b,EnqueueProgramBatchSelector=0x10c,ProgramBatchDrawLimit=8,
       ImageTarget=1,ImageTexture=2,ImageDepth=4,ImageStencil=8 };
// EAGL scalar and framebuffer swap notifications share selector0x2c1.
// Identity/transaction are opaque UInt32 tokens, not addresses.
struct GraphicsNotification {uint32_t version,identity,transaction,layer;};
typedef char GraphicsNotificationSize[sizeof(GraphicsNotification)==16?1:-1];
inline bool validate(const GraphicsNotification &s) {
    return s.version==Version && s.identity && s.transaction && s.layer<=2;
}
enum { Success=0, Error=0xe00002bcU, NoMemory=0xe00002bdU,
       BadArgument=0xe00002c2U, Busy=0xe00002d5U,
       Pending=0xe00002d6U, NotReady=0xe00002d8U };
struct Frame {
    uint32_t version,operation,target,source,background,flags,reserved[2];
};
struct Receipt { uint32_t version,fence; };
// Shared-client import creates a task-authorized, pinned image. The opaque
// resource ID belongs to that share group. Mapping into NV/NV2 is deferred
// until submission; neither the reply nor the request contains a GPU address.
struct ImportSurface { uint32_t version,surface,roles,reserved; };
struct ImageResource { uint32_t version,surface;uint64_t resource;TegraDisplay::Geometry geometry; };
struct ResourceFrame {
    uint32_t version,operation;uint64_t target,source,background;uint32_t flags,reserved;
};
// Four clip-space positions followed by four UV vec4s, triangle strip. Only
// affine 2D copy is accepted here. IEEE754 words are copied into kernel-owned
// storage; no address, shader, packet or borrowed Apple vertex record crosses
// this ABI. Pixel scissor uses the full target's viewport coordinate system.
struct ImageQuad {
    uint32_t version,flags;uint64_t target,source;
    uint32_t positions[16],uv[16];
    uint32_t x,y,width,height;
};
// A partial premultiplied source-over draw. Background is an independent
// full-target snapshot with the same dimensions as the target. Source UVs may
// rotate/crop/scale; background UVs are derived from screen position. Opacity
// is Q8 (256=1). Existing target pixels outside coverage remain unchanged;
// callers that need a new full image must initialize those pixels separately.
struct ImageComposite {ImageQuad quad;uint64_t background;uint32_t opacity,reserved;};
typedef char ImageCompositeSize[sizeof(ImageComposite)==184?1:-1];
typedef char ImportSurfaceSize[sizeof(ImportSurface)==16?1:-1];
typedef char ImageResourceSize[sizeof(ImageResource)==48?1:-1];
typedef char ResourceFrameSize[sizeof(ResourceFrame)==40?1:-1];
typedef char ImageQuadSize[sizeof(ImageQuad)==168?1:-1];
typedef char FrameSize[sizeof(Frame)==32?1:-1];
typedef char ReceiptSize[sizeof(Receipt)==8?1:-1];
inline bool validate(const Frame &f) {
    return f.version==Version && (f.operation==Copy || f.operation==SourceOver) &&
        f.target && f.source && f.target!=f.source && !(f.flags&~WholeImageFlags) &&
        !f.reserved[0] && !f.reserved[1] &&
        (f.operation==Copy?!f.background:(f.background && f.background!=f.target));
}
inline bool imageResourceID(uint64_t id) {
    return (id&0x8000000000000000ULL) && (uint32_t)id && (uint32_t)(id>>32)!=0x80000000U;
}
inline bool validate(const ImportSurface &r) {
    return r.version==Version && r.surface && r.roles && !(r.roles&~3U) && !r.reserved;
}
inline bool validate(const ResourceFrame &f) {
    return f.version==Version && (f.operation==Copy || f.operation==SourceOver) &&
        imageResourceID(f.target) && imageResourceID(f.source) && f.target!=f.source &&
        !(f.flags&~WholeImageFlags) && !f.reserved &&
        (f.operation==Copy?!f.background:(imageResourceID(f.background) && f.background!=f.target));
}
inline bool validate(const ImageQuad &q) {
    if(q.version!=Version || (q.flags&~(LinearFilter|OpaqueTargetAlpha)) ||
       !imageResourceID(q.target) || !imageResourceID(q.source) || q.target==q.source ||
       !q.width || !q.height || q.x>4096 || q.y>4096 ||
       q.width>4096-q.x || q.height>4096-q.y)return false;
    for(unsigned i=0;i<4;++i) {
        // Integer comparison of IEEE754 magnitudes excludes NaN/Inf and
        // confines XY to +/-16, UV to [0,1], Z to zero and W to one. No kernel
        // VFP state is touched. Signed zero is accepted for Z and UV.
        if((q.positions[i*4]&0x7fffffffU)>0x41800000U ||
           (q.positions[i*4+1]&0x7fffffffU)>0x41800000U ||
           (q.positions[i*4+2]&0x7fffffffU) || q.positions[i*4+3]!=0x3f800000U ||
           (q.uv[i*4]&0x7fffffffU)>0x3f800000U ||
           ((q.uv[i*4]&0x80000000U) && (q.uv[i*4]&0x7fffffffU)) ||
           (q.uv[i*4+1]&0x7fffffffU)>0x3f800000U ||
           ((q.uv[i*4+1]&0x80000000U) && (q.uv[i*4+1]&0x7fffffffU)) ||
           (q.uv[i*4+2]&0x7fffffffU) || q.uv[i*4+3]!=0x3f800000U)return false;
    }
    return true;
}
inline bool validate(const ImageComposite &q) {
    return validate(q.quad) && imageResourceID(q.background) && q.background!=q.quad.target &&
        q.opacity<=256 && !q.reserved;
}
}
#endif
