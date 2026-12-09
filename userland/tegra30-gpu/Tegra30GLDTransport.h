/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef TEGRA30_GLD_TRANSPORT_H
#define TEGRA30_GLD_TRANSPORT_H
#include "Tegra30GraphicsABI.h"
#include "Tegra30RenderABI.h"
#include <stddef.h>
namespace TegraRender {struct ProgramFrame;}
namespace TegraGPUProgram {struct Layout;}
namespace TegraGLDTransport {
uint32_t allocateAttachment(uint32_t shared,const TegraAttachment::Allocate &,TegraRender::ImageResource *);
uint32_t clearAttachment(uint32_t shared,const TegraAttachment::Clear &);
// Initialize to zero before first open. An open device must be closed before
// reuse; failure leaves the complete caller record unchanged.
struct Device { uint32_t connection; TegraGraphics::DeviceInfo info; };
int open(Device *device);
// Apple gldInitializeLibrary supplies borrowed IOService ports indexed by
// renderer mask. Open that exact service, without matching another GPU.
int openService(uint32_t service,Device *device);
uint32_t configuration(const Device *,uint64_t output[5]);
void close(Device *device);
int openShared(const Device *,uint32_t *connection);
void closeShared(uint32_t *connection);
// Create only a context and attach the caller's existing shared connection.
// The shared port is borrowed and is never closed by these functions. Open
// failure preserves output; close requires the owner to retire work first.
int openContext(const Device *,uint32_t shared,uint32_t *connection);
void closeContext(uint32_t *connection);
// Zero initialize. These are transport endpoints, not private Apple GLD
// objects. Their owning renderer must drain DMA/resources before close.
struct Session { uint32_t shared,context,privateBytes; };
int openSession(const Device *,Session *);
void closeSession(Session *);
// One original IOAccelContextFinish query (selector0, no arguments).
// Preserve raw IOReturn: 0xe00002d6 means pending, not success. No implicit
// retries, flush, presentation or resource retirement occurs here.
uint32_t finish(const Session *);
// Private shared-client barrier includes orphaned jobs and target cache
// retirement. This performs one poll; Pending is not successful readback.
uint32_t surfaceBarrier(uint32_t shared);
// Release a native scaler or display gate. Pixel reads remain deferred behind
// the provider completion barrier; accepted notification is not a GPU fence.
uint32_t signalGraphicsNotification(const Session *,const TegraRender::GraphicsNotification &);
// Zero initialize; unmap before closeSession. Values are task mappings only.
// Mapping errors preserve output; cleanup failure preserves a handle so the
// caller can retry unmapping instead of losing the mapped connection.
struct ContextMemory { uint32_t connection,address[3],bytes[3]; };
int mapContextMemory(const Session *,ContextMemory *);
int unmapContextMemory(ContextMemory *);
// Apple resource finalizer: shared selector2 with one uint64 resource ID.
// The caller invokes this only after its real fence/resource ownership rules
// permit release; a transport error is not retried automatically.
int releaseResource(Session *,uint64_t resourceID);
// Returns an exact, validated wire reply. Failure preserves reply and size;
// transport failure does not prove submission was not accepted by hardware.
// Selector3 request/replacement transport, preserving caller output on failure.
// Returned addresses pass structural bounds only; ownership belongs to kernel.
int requestBuffer(Session *,const TegraGraphics::RequestDataBuffer &,void *,size_t *);
int submit(Session *,const TegraGraphics::SubmitRequest &,void *,size_t *);
// Tegra GLD private full-surface primitive on Apple's context connection.
// Raw status is preserved; receipt is changed only on a valid accepted reply.
// A transport/reply error may follow an accepted job: never retry blindly.
uint32_t submitFrame(const Session *,const TegraRender::Frame &,TegraRender::Receipt *);
// Checked affine texture-copy quad; no raw Apple packed vertex record or GPU
// addresses. Submission is asynchronous and follows the same fence contract.
// Bounded owned shader/attribute snapshot; IOKit uses OOL input for its size.
// Raw errors and malformed replies preserve receipt; never retry blindly.
uint32_t submitProgram(const Session *,const TegraRender::ProgramFrame &,TegraRender::Receipt *);
// Internal GLD continuation after shader validation. Only resource IDs may
// change between validation and this call; the caller owns the frame and
// holds its registry mutex. Frame state is rechecked; kernel admission still
// independently validates the complete owned input, including both shaders.
uint32_t submitCheckedProgram(const Session *,const TegraRender::ProgramFrame &,
                              const TegraGPUProgram::Layout &,TegraRender::Receipt *);
uint32_t enqueueCheckedProgram(const Session *,const TegraRender::ProgramFrame &,
                              const TegraGPUProgram::Layout &,TegraRender::Receipt *);
uint32_t submitProgramBatch(const Session *,const TegraRender::ProgramFrame *const *,uint32_t,
                            TegraRender::Receipt *);
// Immutable, locally collected wire records; the kernel validates every draw.
uint32_t submitPackedProgramBatch(const Session *,const void *,size_t,TegraRender::Receipt *);
uint32_t registerProgramCode(const Session *,const TegraRender::ProgramFrame &,uint64_t *);
// Native collectors retain their wire workspace and previously checked
// layouts. Kernel admission independently validates every frame again.
uint32_t submitCheckedProgramBatch(const Session *,const TegraRender::ProgramFrame *const *,
    const TegraGPUProgram::Layout *,uint32_t,TegraRender::Receipt *,void *workspace,size_t capacityBytes);
uint32_t submitComposite(const Session *,const TegraRender::ImageComposite &,TegraRender::Receipt *);
uint32_t submitQuad(const Session *,const TegraRender::ImageQuad &,TegraRender::Receipt *);
uint32_t submitFrame(const Session *,const TegraRender::ResourceFrame &,TegraRender::Receipt *);
// Share-group image import/finalization. Import failure preserves output.
// A malformed success reply may already own a kernel resource: the endpoint
// must eventually close; do not blindly retry after a transport/reply error.
uint32_t importSurface(uint32_t shared,const TegraRender::ImportSurface &,TegraRender::ImageResource *);
uint32_t releaseImage(uint32_t shared,uint64_t resource);
}
#endif
