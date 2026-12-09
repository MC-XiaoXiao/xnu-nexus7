/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef TEGRA30_GLD_OBJECTS_H
#define TEGRA30_GLD_OBJECTS_H
#include <stdint.h>
#include "Tegra30GLDShader.h"
#include "Tegra30GLDImage.h"
#include "Tegra30RenderABI.h"
namespace TegraGLDObjects {
// libGFXShared requires 4/0/0x42; word3 is a family tag restricted to bits8..15,
// NOT a build number. Private Tegra tag; never use SGX554's family 0x7000.
enum { ABIMajor=4,ABIMinor=0,ABICompat=0x42,RendererFamily=0x7e00 };
// Native 10B329 GLD/CGL error domain; IOReturn transport codes stay internal.
enum { Success=0,BadState=10007,BadValue=10008,BadDisplay=10006,
       BadOperation=10010,BadAddress=10014,BadCodeModule=10015,BadAlloc=10016 };
int initialize(const uint32_t *services,const uint8_t *grouped,uint32_t mask,
               void *opaque0,void *opaque1,uint32_t flags);
void terminate();
// This is the loader ABI version, not an advertised GLES capability set.
int version(uint32_t *,uint32_t *,uint32_t *,uint32_t *);
int createDevice(void **output,uint32_t mask,void *state);
int destroyDevice(void *device);
// Native loader slot21 returns a borrowed C string, never a CGL error code.
// API version/extension strings remain empty while their full backend
// implementations are incomplete; fixed-format discovery is independent.
const char *deviceString(void *device,uint32_t selector);
// Original gliQueryRendererInfo passes one writable ARM32 0x84-byte node.
// The engine owns allocation and next-link construction. No GLD pointer or
// borrowed descriptor is retained in the result; only implemented formats
// are reported. Device-string API/extension selection remains independent.
struct RendererInfo {
    uint32_t next,renderer,flags,bufferModes,colorModes,accumModes;
    uint32_t depthModes,stencilModes,mask;
    uint32_t reserved[24];
};
typedef char RendererInfoBytes[sizeof(RendererInfo)==0x84?1:-1];
typedef char RendererInfoMaskOffset[__builtin_offsetof(RendererInfo,mask)==0x20?1:-1];
int populateRendererInfo(void *device,RendererInfo *output);
// The engine reads this ARM32 linked-list node before context creation.
int choosePixelFormat(void **output,const int32_t *attributes);
int destroyPixelFormat(void *format);
int createShared(void *device,void **output,void *state);
int destroyShared(void *shared);
enum { ContextCapabilitiesBytes=0x25c,NativeTextureUnits=8 };
// Six native creation arguments. Pixel format is copied from a readable
// 52-byte Apple node (including engine-owned copies). state is a writable
// native capability structure; verified limits are published only on success,
// preserving GLE's other seeded fields. The three pointers are borrowed until
// destruction. Full dispatch, drawable and DMA initialization remain separate.
int createContext(void *shared,void **output,const void *pixel,void *state,
                  void *common,void *privateState);
int destroyContext(void *context);
// GLI view binding sends command399 through Mercury's three-argument
// integer bridge. The native SGX backend ignores this command. Acknowledge
// only that hint; other integer operations remain unavailable.
int setInteger(void *context,uint32_t selector,const int32_t *values);
// GLI native-window callback sends selector25c with three in/out words:
// width, height, view flags. Output word0 bit0 allows transforms, bit1 tiled.
// Tegra's linear unrotated backing supports neither; preserve words1/2.
int getInteger(void *context,uint32_t selector,int32_t *values);
// Native image objects hold two borrowed framework pointers. Creation alone
// neither reads the descriptors nor allocates a GPU image. Each kind has its
// own lifetime/parent checks; load/residency remains a separate operation.
int createTexture(void *shared,void **output,const void *descriptor,void *state);
int destroyTexture(void *shared,void *texture);
// Void memory-pressure callbacks retain GL identity and borrowed GLE state.
// Resolve the opaque owner through registered share/context identities.
// Texture/FBO cache resources are released with kernel lease deferral; CPU
// storage remains available for a later load. Uncertain releases quarantine
// the share group until close, rather than retrying ambiguous ownership.
void reclaimTexture(void *shared,void *texture);
// Native BOOL callback (owner,texture,face,level). GPU-written RGBA8/BGRA8
// backings wait for actual completion/cache synchronization before CPU copy.
int restoreTexture(void *shared,void *texture,uint32_t face,uint32_t level);
// Native six-word slot46: owner, texture, face, level, pname, GLint output.
// Apple error domain, not BOOL. Failure preserves the caller's output.
int textureLevelInfo(void *owner,void *texture,uint32_t face,uint32_t level,
                     uint32_t selector,int32_t *value);
// Original GLE unbind callbacks return void. Tegra retains no mutable GPU
// binding cache: each submission owns a snapshot. Unbinding validates the
// context/share/kind without releasing image or pending-job ownership.
void unbindTexture(void *context,void *texture);
void unbindPipeline(void *context,void *pipeline);
void unbindFramebuffer(void *context,void *framebuffer);
void unbindVertexArray(void *context,void *array);
// Original GFXShared geometry update passes (shared,image,flags). Mercury
// ignores flags and marks state+0x10 mask0x2; loading still validates storage.
// This metadata operation does not import, retire or acknowledge GPU work.
// A CPU bitmap revision replaces prior rendered contents; parameter-only
// notifications retain the current GPU-written backing.
int modifyTexture(void *shared,void *texture,uint32_t flags);
// Native boolean result: nonzero means pixels copied, zero requests GLE fallback.
int modifyTextureSubImage(void *context,void *texture,uint32_t level,uint32_t face,
    int32_t x,int32_t y,int32_t z,int32_t width,int32_t height,int32_t depth);
// Native slot45 has sixteen words. A CPU source is normalized into an owned
// IOSurface before asynchronous GR3D upload. Registered CPU-current unpack
// buffers validate GLE's already-resolved CPU pointer and full unpack span;
// no buffer pointer reaches the GPU. Pixel-store skips are applied once.
// Auxiliary/GPU-current/mapped sources keep original GLE fallback.
int uploadTextureSubImage(void *context,void *texture,uint32_t face,uint32_t level,
    int32_t x,int32_t y,int32_t z,int32_t width,int32_t height,int32_t depth,
    uint32_t format,uint32_t type,const void *data,uint32_t sourceAux,
    void *sourceBuffer,uint32_t storageHint);
// Native slot44: copy from the current read FBO into a level-zero color
// texture. BOOL1 requires an accepted GR3D copy; BOOL0 retains GLE fallback.
int copyTextureSubImage(void *context,void *texture,uint32_t face,uint32_t level,
    int32_t x,int32_t y,int32_t z,int32_t sourceX,int32_t sourceY,
    int32_t width,int32_t height,uint32_t flags);
// Native slot48: eight words, destination before source. Copy one complete
// same-size level0 color image. BOOL1 requires accepted GPU work; other
// faces/levels/hints preserve GLE's CPU-storage fallback.
int copyTextureData(void *context,void *destination,uint32_t destinationFace,uint32_t destinationLevel,
    void *source,uint32_t sourceFace,uint32_t sourceLevel,uint32_t flags);
// Native slot26 is BOOL with twelve AAPCS words. GLE supplies a positive
// source rectangle, destination origin and destination/source scale factors.
// Color-only level0 blits use owned GPU quads; zero preserves GLE fallback.
int blitFramebuffer(void *context,int32_t sourceX,int32_t sourceY,int32_t width,int32_t height,
    float destinationX,float destinationY,float scaleX,float scaleY,uint32_t mask,uint32_t filter,uint32_t flags);
// Native slot39 is BOOL. Keep CPU mipmap generation in GLE; restore a
// GPU-written base to already allocated CPU storage when available, but
// never report the derived mipmap levels as generated by this backend.
// A valid loaded 1x1 base has no derived levels and completes as a no-op.
int generateTextureMipmaps(void *context,void *texture,uint32_t face,uint32_t flags);
// GLE passes (share,pipeline,flags) at plugin+22c. The current SGX entry
// returns success without consuming borrowed state. Compilation/submission
// reads that state afresh and owns a snapshot; this does not upload or wait.
int modifyPipeline(void *shared,void *pipeline,uint32_t flags);
// Native driver-private pipeline information, not GL link status or resource
// limits. This backend has no opaque native diagnostic record; a valid query
// writes a zero ARM32 handle. Compilation remains at the submission boundary.
int pipelineProgramInfo(void *context,void *pipeline,uint32_t request,uint32_t *info);
// BOOL load/residency for one linear level0 IOSurface GL_TEXTURE_2D or native
// renderbuffer (descriptor2802). Renderbuffers acquire only ImageTarget roles;
// sampled 2D images acquire ImageTexture roles. Load
// establishes an authorized kernel image resource; NV/NV2 mapping and cache
// publication occur at actual submission. No shader/draw is acknowledged.
int loadTexture(void *shared,void *texture);
int isTextureResident(void *shared,void *texture);
// Regular RGBA8/BGRA8 texture levels may also be framebuffer color targets.
// Owned backing carries sample/target roles; GPU-written contents remain
// authoritative until restored to CPU storage or replaced by a CPU upload.
// Retains and validates IOSurface backing only. It leaves Apple mutable dirty
// state intact and does not acknowledge gldLoadTexture/residency. Call again
// for each descriptor revision; an older cached binding is never a substitute
// for validating the current framework descriptor.
int prepareTextureSurface(void *shared,void *texture,TegraGLDImage::Image &,
                          const TegraGLDImage::Runtime *runtime=0);
int createSampler(void *shared,void **output,const void *descriptor,void *state);
int destroySampler(void *shared,void *sampler);
// Original GLE context initialization creates its default VA through four
// arguments: share, output, borrowed descriptor and per-renderer mutable
// state. This owns only a registered VA identity; native TCL still packs and
// validates client attributes at submission. No GPU buffer is allocated here.
int createVertexArray(void *shared,void **output,const void *descriptor,void *state);
// Metadata notifications do not upload client attributes. Every native draw
// owns a fresh packed snapshot, so the backend has no VA cache to invalidate.
int modifyVertexArray(void *owner,void *array,uint32_t flags);
// Native five-word BOOL callback. There is no GPU VA or memory-plugin path:
// zero retains GLE's CPU packing, without claiming GPU cache synchronization.
int flushVertexArray(void *owner,void *array,void *memory,void *buffer,uint32_t flags);
int destroyVertexArray(void *shared,void *array);
void reclaimVertexArray(void *shared,void *array);
// Native initialization also creates CPU working buffers. Identity/lifetime
// alone does not acknowledge GPU upload/residency; load/subdata stay separate.
int createBuffer(void *shared,void **output,const void *descriptor,void *state);
int destroyBuffer(void *shared,void *buffer);
void reclaimBuffer(void *shared,void *buffer);
int createFramebuffer(void *shared,void **output,const void *descriptor,void *state);
int destroyFramebuffer(void *shared,void *framebuffer);
void reclaimFramebuffer(void *shared,void *framebuffer);
// Original slot65 is void(context,FBO,count,GLenum array). Color discard
// retires the reloadable target cache with kernel lease deferral. This hint
// does not clear pixels, discard attachment identity or acknowledge a fence.
void discardFramebuffer(void *context,void *framebuffer,int32_t count,const uint32_t *attachments);
// Native GLEngine checks mutable+29 rather than the BOOL return when testing
// completeness. A supported color0 requires both an attached texture resource
// and independent target resource. Failure marks incomplete without consuming
// dirty+28; success clears dirty/incomplete after kernel resource admission.
int loadFramebuffer(void *shared,void *framebuffer);
// Validate the current native attachment and retain its IOSurface backing.
// Returned geometry is user state only: the kernel must authorize/import its
// ID again. No dirty bits, FBO completeness or GPU residency are acknowledged.
int prepareFramebufferSurface(void *shared,void *framebuffer,TegraGLDImage::Image &,
                              const TegraGLDImage::Runtime *runtime=0);
// The real common/private context states supplied by GLEngine contain read
// and draw framebuffer handles at private+1c4/+1c0. Zero is the unsupported
// default drawable here. The current handle is resolved anew on every call.
int prepareContextFramebuffer(void *context,bool draw,TegraGLDImage::Image &,
                              const TegraGLDImage::Runtime *runtime=0);
// Internal affine copy submission after the caller has established shader,
// sampler and blend compatibility. Positions/UVs are explicit Tegra vec4s,
// never a guessed Apple packed record. Resolves the current native draw FBO
// and same-share texture, imports backing and retains async fence ownership.
// Raw TegraRender/IOReturn status; errors preserve receipt, no automatic retry.
uint32_t submitTextureQuad(void *context,void *texture,const uint32_t positions[16],
    const uint32_t uv[16],const uint32_t scissor[4],uint32_t flags,TegraRender::Receipt &);
// Internal premultiplied source-over only. Caller must prove blend/sampler/
// shader compatibility and provide a distinct full-target background snapshot.
// Pixels outside the draw stay as they were; this does not initialize target.
uint32_t submitTextureComposite(void *context,void *texture,void *background,const uint32_t positions[16],
    const uint32_t uv[16],const uint32_t scissor[4],uint32_t flags,uint32_t opacity,TegraRender::Receipt &);
// One original selector0 finish query. Only a real successful completion
// returns the recorded fence; Pending/cache failure leaves receipt unchanged.
uint32_t finishTextureQuad(void *context,TegraRender::Receipt &);
// Internal bridge for prevalidated GLES2 triangle list/strip/fan windows.
// These pointers are explicit caller snapshots, not an Apple state layout.
// Native flags8002/2 and per-mode window capacities are verified through
// original ARMv7 public IMM/TCL paths. Automatic state selection stays gated.
struct ProgramQuad {
    void *vertexPipeline,*fragmentPipeline;
    const void *vertexVectors;size_t vertexBytes;
    const void *fragmentVectors;size_t fragmentBytes;
    void *textures[16];uint32_t linearMask,scissor[4];
    const void *descriptor;size_t descriptorBytes;
    const void *packed;size_t packedBytes;
    uint32_t primitiveFlags,primitiveMode,vertexCount;
};
#ifdef __arm__
typedef char ProgramQuadBytes[sizeof(ProgramQuad)==136?1:-1];
#endif
// Compiles current same-share pipeline descriptors, copies native uniforms
// and packed vertices, resolves sampler GL units and the current native FBO,
// and submits selector105. No borrowed pointer enters the kernel request.
// Shares pending/uncertain ownership and finishTextureQuad with other draws.
// Errors preserve receipt; no retry after uncertain transport completion.
uint32_t submitProgramQuad(void *context,const ProgramQuad &,TegraRender::Receipt &,
                          const TegraGLDShader::Runtime *runtime=0);
// Same bounded draw, resolving the current monolithic GLES2 program from
// native context/common state. The six explicit pipeline/vector fields in
// ProgramQuad must be zero; textures, packing and raster state stay explicit.
// Original constructor/use/update stores prove these associations. Rejects
// stale/foreign handles, separable stages and uniform blocks; re-reads current
// descriptors/vectors on every call. Inputs remain borrowed until return.
uint32_t submitCurrentProgramQuad(void *context,const ProgramQuad &,TegraRender::Receipt &,
                                 const TegraGLDShader::Runtime *runtime=0);
// Additionally resolves active GL_TEXTURE_2D units and their native paired
// samplers. Explicit textures/linearMask must be zero. Nearest/linear min
// and mag filters are independent; S/T permit clamp, repeat or mirror repeat
// subject to GLES2 NPOT limits. Noncomparison/LOD/aniso state is default.
// Packing/scissor and raster compatibility remain
// explicit; this internal entry does not publish an Apple draw callback.
uint32_t submitBoundProgramQuad(void *context,const ProgramQuad &,TegraRender::Receipt &,
                               const TegraGLDShader::Runtime *runtime=0);
// Also decodes native viewport/raster/scissor. Explicit scissor must be zero.
// A no-fragment viewport/scissor succeeds with submitted=false and preserves
// receipt; queued work sets submitted=true. Errors preserve both outputs.
// Premultiplied source-over appends a bounded rt1 target-read fragment
// epilogue; straight alpha, additive, screen and supported Porter-Duff
// equations share that bounded target read. Partial color masks preserve
// disabled target lanes. Packing and primitive selection remain explicit/private.
uint32_t submitRasterProgramQuad(void *context,const ProgramQuad &,TegraRender::Receipt &,
                                bool &submitted,const TegraGLDShader::Runtime *runtime=0);
// Native private +54/+58 callbacks. Every successfully created context owns
// a CPU staging window before it can be handed to GLEngine. Begin/TCL writes
// directly to the allocator result and has no null-result branch. Validated
// list layouts advertise up to sixty vertices at at most 256 bytes each;
// unknown/rejected layouts retain a six-vertex window at the native int16
// stride limit. The existing allocation covers both bounds. Strip/fan use four.
enum { NativePrimitiveCapacity=60,NativePrimitiveStrideLimit=0x7fff,
       NativePrimitiveBytes=6*NativePrimitiveStrideLimit,NativePrimitivePackedBytes=6*256 };
typedef char NativePrimitiveStorageFits[NativePrimitiveCapacity*256<=NativePrimitiveBytes?1:-1];
// Native private context table, distinct from the loader's 122-entry table.
// uintptr_t permits host verification; the actual ARM bundle writes 26 words.
struct ContextDispatch { uintptr_t callbacks[26]; };
// Native loader+48 returns dispatch flags, not CGL/IOReturn. Flags 4|1
// keep GLEngine's hardware renderer and generic IMM/TCL vertex submission.
// State is sampled at each submission; this boundary neither consumes dirty
// words nor completes pending work. Rejected registered contexts latch GL502.
uint32_t updateDispatch(void *context,void *dispatch,void *dirtyState);
// Native loader+4c/+50 return framebuffer state flags, not CGL errors.
// Resolve the current private read/draw handle and validate/load its existing
// IOSurface or ordinary RGBA8/BGRA8 texture FBO. Success1 keeps the generic dispatch; unsupported bindings
// return0 and latch GL502. This does not implement pixel reads or a drawable.
uint32_t updateFramebuffer(void *context,uint32_t flags,bool draw);
#ifdef __arm__
typedef char ContextDispatchBytes[sizeof(ContextDispatch)==0x68?1:-1];
#endif
// These callbacks are published by gldPopulateContextDispatch. Automatic GLES
// dispatch/capability selection remains a separate boundary.
// A valid live context always returns its owned staging window, even with work
// pending. Allocation does no malloc or transport. The submit callback consumes
// one allocation, verifies actual native descriptor/stride/pointers and initial
// 8002 or subsequent2 flags, and accepts bounded mode4/5/6 windows,
// and resolves program, textures and raster without explicit ProgramQuad input.
// One/two-vertex windows produce no primitive and preserve pending work.
// Rejections latch the first context-owned driver GL error. A valid primitive owns
// a bounded CPU snapshot before waiting for previous pending work; only a real
// finish Success retires that job and admits the new one. Completion I/O drops
// the registry mutex while guarding context/endpoint lifetime. Associations
// are re-resolved under the same lock on return; no borrowed object pointer is
// kept across I/O. GLEngine must not retain the window past destruction.
void *allocatePrimitiveVertices(void *context,int32_t mode,uint32_t *capacity);
uint32_t getError(void *context);
// Apple GLD returns IOReturn here. Flush does not wait or retire work; wait
// retries only native Pending and clears pending on proven completion. All
// accepted Tegra draws submit immediately, making finish equivalent to wait.
// A wait guards endpoint lifetime without holding the registry mutex over I/O.
uint32_t flushContext(void *context);
// CGL status: GLI image mode (context,1,0,image) and original GLE buffer
// modes (context,3,0/1,buffer). No I/O; pending jobs are preserved.
int flushObject(void *context,uint32_t kind,uint32_t flags,void *image);
// Original GLE texture/buffer finish: (context,1/3,0,object). Drain pending
// work in the share group, pinning the caller and object across completion I/O.
int finishObject(void *context,uint32_t kind,uint32_t flags,void *image);
// Native slot31 is BOOL: nonblocking completion query for kind1 texture.
// Kind3 buffer has CPU storage only and accepted draws own vertex copies.
// Pending/unsupported/error return0; texture1 requires real completion.
int testObject(void *context,uint32_t kind,uint32_t flags,void *image);
// Original libGFXShared buffer wait: (shareGroup,3,0,buffer), CGL status.
// Pins the share group and buffer across I/O; rejects foreign/stale objects.
int waitObject(void *shared,uint32_t kind,uint32_t flags,void *buffer);
// Boolean fallback boundary. Zero lets original GLE copy CPU buffer bytes.
// No borrowed descriptor/data access, allocation or transport here.
int bufferSubData(void *context,void *buffer,int32_t offset,int32_t size,const void *data);
// Optional GPU buffer fast paths return BOOL, not CGL status. This backend
// packs GLE-owned CPU data into owned vertex snapshots at draw time, so zero
// leaves load/copy to the original GLE path without acknowledging residency.
int loadBuffer(void *owner,void *buffer);
int copyBufferSubData(void *owner,void *source,void *destination);
// No GPU-writable buffer store exists to read back. Keep GLE's CPU storage,
// buffer identity and pending vertex snapshots unchanged.
void restoreBufferData(void *owner,void *buffer);
void unbindBuffer(void *context,void *buffer);
uint32_t waitContext(void *context);
uint32_t finishContext(void *context);
// Native graphics fence lifecycle. Status is a bit mask, not a CGL error:
// 1 = submitted/pending, 3 = complete; 0 also represents failed progress.
// Set/clear/wait are void. Pending fences retain their producer identity;
// only real context completion detaches them. No queue/compute fence support
// or profiling timestamps are advertised by these graphics operations.
int createFence(void *shared,void **output);
int destroyFence(void *shared,void *fence);
void clearFence(void *owner,void *fence);
void setFenceOnContext(void *context,void *fence);
uint32_t getFenceStatus(void *owner,void *fence);
void waitForFenceOnContext(void *context,void *fence);
// Native slot27: CPU pointer path writes pixels only after target cache
// retirement. A buffer handle returns BOOL0 so GLE obtains CPU storage and
// calls again with a real pointer. Effective pack stride comes from GLE.
int readFramebufferPixels(void *context,int32_t x,int32_t y,int32_t width,int32_t height,
    uint32_t format,uint32_t type,void *output,uint32_t flags,void *buffer);
// Native context reclaim returns an IO status. Drop optional compiled-stage
// caches; submitted work owns snapshots and still requires real completion.
uint32_t reclaimContext(void *context);
// Current GLEngine's nonempty producer flush calls (context,0), ignoring the
// return value. All accepted Tegra draws are already submitted; this callback
// only validates that boundary, preserving pending ownership. It is not a
// drawable/screen presentation. Other flags latch GL_INVALID_OPERATION.
void presentFramebufferData(void *context,uint32_t flags);
uint32_t submitPrimitiveVertices(void *context,uint32_t flags,int32_t mode,uint32_t count);
// Native private +4 callback, void(context, GL clear mask). Supported FBOs
// have color0 with optional D16/S8 attachments. Color clears use owned fixed shaders and current scissor,
// independently of the current GLES program/viewport/blend. First errors are
// latched; queued work is serialized at proven completion outside the mutex.
// Published at private context table+4.
void clearFramebuffer(void *context,uint32_t mask);
// Native slot25: void(context, buffer mask, values). Low bits select color
// attachments; bits100/200 select depth/stencil. Values begin with F32 RGBA.
// F32 depth at+10 and UInt32 stencil at+14 follow RGBA; only selected values
// are initialized. D16/S8 clears share the ordinary glClear retirement path.
void clearFramebufferData(void *context,uint32_t buffers,const uint32_t *values);
// Original GPUSupport program object holds two caller-specific uint32 words.
// GLEngine's GLSL constructor supplies stage-mask/pipeline-array pointers;
// keep them opaque here rather than interpreting them as shader bytes or DMA.
int createProgram(void *shared,void **output,uint32_t,uint32_t);
int destroyProgram(void *shared,void *program);
// Pipeline program creation is a different Apple ABI: the descriptor and
// mutable state are borrowed pointers. Native create does not compile them.
int createPipeline(void *shared,void **output,const void *descriptor,void *state);
int destroyPipeline(void *shared,void *pipeline);
// Internal lazy compilation used by the future draw-state path. No borrowed
// engine/native-PP pointer survives in output. Explicit callbacks are for host
// verification; Apple production uses original GLProgrammability functions.
int compilePipeline(void *shared,void *pipeline,TegraGLDShader::Program &,
                    const TegraGLDShader::Runtime *runtime=0);
}
#endif
