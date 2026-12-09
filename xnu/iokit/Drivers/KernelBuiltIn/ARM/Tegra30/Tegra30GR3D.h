/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef TEGRA30_GR3D_H
#define TEGRA30_GR3D_H
#include <stdint.h>
namespace TegraGR3D {
// GR3D INCR_SYNCPT conditions (Grate tgr_3d.xml.h): RD_DONE only covers
// reads. Resource retirement and the next draw require the full OP_DONE.
enum SyncpointCondition { SyncpointImmediate=0,SyncpointOpDone=1,SyncpointReadDone=2 };
enum { MaxWords=1024, RGB565=0x06,RGBA5551=0x09,RGBA4444=0x0a, RGBA8888=0x0d, BGRA8888=0x0e };
inline uint32_t colorElement(uint32_t format) {
    return format==RGB565 || format==RGBA5551 || format==RGBA4444?2U:
        (format==RGBA8888 || format==BGRA8888)?4U:0U;
}
// DMA ranges are obtained from kernel-owned, pinned resources in the GR3D
// MC/IOMMU domain. No task VA/physical-address conversion happens here.
struct Buffer { uint32_t dma,bytes; };
struct Image { Buffer buffer;uint32_t width,height,pitch,format; };
struct CopyQuad { Image target,texture;Buffer vertices;bool linearFilter,opaqueAlpha; };
struct Clip {uint32_t x,y,width,height;};
// Same texture-copy shader and owned bindings; leaves pixels outside the
// rasterized/scissored quad untouched. Vertex semantics are checked upstream
// before immutable kernel storage is imported into the GPU domain.
struct ClippedCopyQuad {CopyQuad image;Clip clip;};
// Full-image source-over with premultiplied colors. Source/background/target
// have equal dimensions and the caller supplies full-image, pixel-center UVs.
// Output storage cannot alias either sampled image: GLES framebuffer feedback
// is not used. Partial draws require a separate background-preservation path.
struct SourceOverQuad { CopyQuad source;Image background; };
// Affine source-over with independent screen-space background UV and Q8
// opacity. Background matches target dimensions; source may differ. Outside
// coverage/scissor the existing target is preserved, not initialized/copied.
struct CompositeQuad {SourceOverQuad image;Clip clip;uint32_t opacity;};
struct CommandBuffer { uint32_t words[MaxWords],count; };
// Fixed texture-copy pipeline. Vertices contain four clip-space vec4 positions
// followed by four vec4 UVs (128 bytes), non-indexed triangle strip. This is
// a backend primitive, not a GLES/GLD implementation and not alpha blending.
// Shader sources are in Shaders/. State reset is the Grate Tegra30 subset.
bool buildCopyQuad(const CopyQuad &,CommandBuffer &,uint32_t ownedSyncpoint);
bool validateCompositeBindings(const CompositeQuad &,uint32_t ownedSyncpoint);
bool buildCompositeQuad(const CompositeQuad &,CommandBuffer &,uint32_t ownedSyncpoint);
bool validateCompositeQuad(const CommandBuffer &,const CompositeQuad &,uint32_t ownedSyncpoint);
bool validateCopyBindings(const CopyQuad &,uint32_t ownedSyncpoint);
bool validateClippedCopyBindings(const ClippedCopyQuad &,uint32_t ownedSyncpoint);
bool buildClippedCopyQuad(const ClippedCopyQuad &,CommandBuffer &,uint32_t ownedSyncpoint);
bool validateClippedCopyQuad(const CommandBuffer &,const ClippedCopyQuad &,uint32_t ownedSyncpoint);
bool validateSourceOverBindings(const SourceOverQuad &,uint32_t ownedSyncpoint);
// Matches every packet/value to the fixed pipeline and kernel-owned resource
// bindings; gather, indirect writes, foreign syncpoints/shaders are rejected.
bool validateCopyQuad(const CommandBuffer &,const CopyQuad &,uint32_t ownedSyncpoint);
bool buildSourceOverQuad(const SourceOverQuad &,CommandBuffer &,uint32_t ownedSyncpoint);
bool validateSourceOverQuad(const CommandBuffer &,const SourceOverQuad &,uint32_t ownedSyncpoint);
}
#endif
