/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef TEGRA30_GLD_IMAGE_H
#define TEGRA30_GLD_IMAGE_H
#include <stdint.h>
#include <stddef.h>
#include "Tegra30DisplayABI.h"
#include "Tegra30AttachmentABI.h"
namespace TegraGLDImage {
enum { MaxDimension=2048 };
enum { DescriptorBytes=0xf8,FramebufferDescriptorBytes=0xcc,FramebufferStateBytes=0x30 };
enum { CpuDescriptorBytes=0x110 };
enum { CpuLevelBytes=CpuDescriptorBytes-DescriptorBytes, MaxMipLevels=12 };
// Current GLE CPU level zero follows the common descriptor at +f8. Its
// State3000 has tightly copied pixels; native CA's state3100 borrows caller
// pixels with an input-element storage width. row/bytes bound that source,
// excluding unneeded final-row padding.
struct CpuImage { uint32_t width,height,format,address,row,bytes,outputFormat,generation,type; };
inline bool renderable(const CpuImage &image) {
    return image.type==0x1401 && (image.format==0x1907 || image.format==0x1908 || image.format==0x80e1);
}
bool decodeCpu(const void *descriptor,size_t bytes,CpuImage &);
// Logical level geometry may exist before a CPU bitmap is allocated (NULL
// TexImage data). This variant does not authorize reading pixel storage.
bool decodeCpuLayout(const void *descriptor,size_t bytes,CpuImage &);
struct CpuMipChain {
    uint32_t count;
    CpuImage levels[MaxMipLevels];
};
// Complete POT client/CPU-resident levels in the original GLE texture object.
bool decodeMipChain(const void *descriptor,size_t bytes,CpuMipChain &);
size_t mipDescriptorBytes(const void *descriptor,size_t commonBytes);
// Native glRenderbufferStorage's geometry-only, single-sample RGBA8 class
// (3002). Its generation changes on every storage replacement, including a
// same-size allocation. It owns no CPU bitmap and cannot be a GL sampler.
bool decodeColorRenderbuffer(const void *descriptor,size_t bytes,CpuImage &);
struct Attachment {uint32_t width,height,format,generation;};
bool decodeAttachment(const void *descriptor,size_t bytes,Attachment &);
// A bounded allocated destination may still carry native GPU-current flags.
// This does not authorize uploading its stale contents to a new backing.
bool decodeCpuDestination(const void *descriptor,size_t bytes,CpuImage &);
// Logical image properties derived from the current native descriptor;
// querying them neither allocates backing nor acknowledges an upload.
struct LevelInfo {
    uint32_t width,height,internalFormat,red,green,blue,alpha,luminance,intensity,depth,stencil;
};
bool levelInfo(const void *descriptor,size_t bytes,LevelInfo &);
uint32_t pixelBytes(uint32_t format,uint32_t type);
// Actual GLE pixel-store record is 32 bytes. Offsets0x10/0x14 are skip rows /
// pixels; image height/stride/skip images apply to 3D and are ignored by 2D.
struct Unpack2D {uint32_t row,offset,bytes;};
bool decodeUnpack2D(const void *store,size_t bytes,uint32_t width,uint32_t height,
                    uint32_t format,uint32_t type,Unpack2D &);
struct Binding;
// Read a bounded region after kernel completion/cache retirement. GLE has
// already clipped coordinates and adjusted the destination pointer; row is
// its effective pack stride. Bytes outside logical output pixels are kept.
bool readRegion(const Binding &,uint32_t x,uint32_t y,uint32_t width,uint32_t height,
                uint32_t format,uint32_t type,void *destination,uint32_t row);
// Source uses bounded storage from decodeCpu or the native upload callback's
// unpack layout. A descriptor-derived caller pointer requires GLE client
// storage; an explicit upload is copied before its callback returns. Destination
// has canonical GR3D rows. Alpha8 expands to RGBA(0,0,0,A), RGB8 to
// (R,G,B,1), L8 to (L,L,L,1), and LA8 to (L,L,L,A). The upload keeps
// GLES channel semantics; it does not premultiply caller colors.
// Packed RGB565/RGBA4444/RGBA5551 are little-endian native ARM uint16
// pixels; expand normalized components to the nearest RGBA8 value.
bool copyCpuPixels(const CpuImage &,const void *source,size_t sourceBytes,
                   void *destination,size_t destinationBytes,uint32_t row);
// Restore GLE's allocated CPU bitmap from a canonical RGBA8/BGRA8 backing.
// Caller must complete GPU writes and synchronize target caches beforehand.
// The destination format/type and row extent come from the current descriptor.
bool restoreCpu(const CpuImage &,const Binding &);
// Borrowed ARM32 engine descriptor, not a GPU resource or a host pointer.
struct Candidate { uint32_t id,width,height,kind; };
bool decodeSurface(const void *descriptor,size_t bytes,Candidate &);
// Revalidate descriptor format/geometry against the actual retained backing,
// including while a matching ID is already resident. No lookup or mutation.
bool matchesSurface(const void *descriptor,size_t bytes,const TegraDisplay::Geometry &);
// Current GLEngine FBO descriptor: ten 16-byte attachment records, mask+c8;
// per-renderer mutable state contains ten ARM32 GLD texture handles. This
// decoder supports a single GL_TEXTURE_2D (kind3) or renderbuffer (kind2000)
// at COLOR_ATTACHMENT0, face/level/layer zero, plus optional RBOs in depth8 /
// stencil9. The owner checks each registered image's kind, format and matching
// dimensions. No dirty state or completeness/load is acknowledged here.
bool decodeFramebuffer(const void *descriptor,size_t descriptorBytes,
                       const void *state,size_t stateBytes,uint32_t &texture);
struct Attachments {uint32_t color,depth,stencil;};
bool decodeFramebuffer(const void *descriptor,size_t descriptorBytes,
                       const void *state,size_t stateBytes,Attachments &);
// Lookup returns an owned IOSurface reference. It is released on failure,
// successful replacement or texture destruction. Runtime callbacks must not
// reenter the GLD library, whose owner serializes these operations.
struct Runtime {
    uintptr_t (*lookup)(uint32_t id);
    bool (*describe)(uintptr_t surface,uint32_t id,TegraDisplay::Geometry &);
    void (*release)(uintptr_t surface);
};
struct Image { uint32_t id,kind;TegraDisplay::Geometry geometry; };
// Zero initialize. A retained surface keeps its task-visible backing alive;
// it does not establish an SMMU mapping, DMA lease or texture residency.
struct Binding { uintptr_t surface;Image image;Runtime runtime; };
bool prepare(const void *descriptor,size_t bytes,Binding &,Image &,
             const Runtime *runtime=0);
// Allocate a fresh task-owned IOSurface and populate it before publication.
// RGB8 targets use canonical RGBA storage with opaque alpha; each driver
// writer must preserve that invariant. RGBA8/BGRA8 retain alpha as written.
// Never modify a previous backing that an accepted GPU job may still sample.
bool prepareCpu(const void *descriptor,size_t bytes,Binding &,Image &);
bool prepareCpuTarget(const void *descriptor,size_t bytes,Binding &,Image &);
bool prepareMipChain(const CpuMipChain &,Binding &,Image &);
// Geometry-only native RGBA8/RGB565/RGBA4/RGB5_A1 RBOs use real4/2-byte backing.
// GPU-current storage must reuse its retained generation, never allocate here.
bool prepareColorRenderbuffer(const void *descriptor,size_t bytes,Binding &,Image &);
// Own a canonical snapshot of a bounded CPU upload region. Source row may
// include GL unpack alignment padding, including RGB rows not divisible by3.
// A null pixel address chooses zero source pixels, retaining format-implied
// alpha1 for RGB/L. Descriptor callers must authorize geometry-only storage
// before using this path; stale GPU/current CPU data must never become zeros.
// Geometry-only packed color targets use actual2-byte backing; borrowed
// packed CPU pixels are still expanded into the canonical RGBA upload format.
bool preparePixels(const CpuImage &,Binding &,Image &);
// Acquire an independent reference to the same validated IOSurface backing.
bool retain(const Binding &,Binding &);
void release(Binding &);
}
#endif
