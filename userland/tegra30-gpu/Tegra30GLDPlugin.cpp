/* SPDX-License-Identifier: BSD-2-Clause
 * Partial Apple GLD plugin: device/share/context/program/pipeline/pixel and
 * texture/sampler/framebuffer object lifecycle.
 * Renderer capabilities and automatic GLES dispatch selection remain gated.
 */
#include "Tegra30GLDObjects.h"
#include <string.h>
// Unavailable Apple GLD functionality uses its native error domain, rather
// than the internal renderer adapter's negative statuses.
static const int Unsupported=TegraGLDObjects::BadCodeModule;
// Original private state callbacks are pure bx-lr. Tegra reads native state
// at each draw, so these notifications need no cached-state action. Preserve
// r0 as the original does, including callers with additional argument words.
static uintptr_t contextStateNoop(uintptr_t context,...) { return context; }
// GLEngine tests this optional direct-draw result; zero continues into its
// generic IMM/TCL path, where private+54/+58 allocate and submit the vertices.
static uint32_t contextDrawFallback(...) { return 0; }
extern "C" {
int gldGetVersion(uint32_t *major,uint32_t *minor,uint32_t *compat,uint32_t *family) {
    return TegraGLDObjects::version(major,minor,compat,family);
}
// ARM AAPCS: six caller words. Original GPUSupport indexes the service array
// and grouping bytes by renderer mask. Opaque hooks are retained, not invoked.
int gldInitializeLibrary(void *arg0,void *arg1,uint32_t arg2,void *arg3,
                         void *arg4,uint32_t arg5) {
    return TegraGLDObjects::initialize((const uint32_t *)arg0,(const uint8_t *)arg1,
        arg2,arg3,arg4,arg5);
}
void gldTerminateLibrary() { TegraGLDObjects::terminate(); }
// This is NOT libGFXShared's 122-symbol table. Original SGX code writes a
// private 0x68-byte context table through +0x64; its callbacks have distinct
// signatures. Keep that size and ABI separate from WireDispatch.
int gldPopulateContextDispatch(void *context,void *dispatch) {
    (void)context;
    if(!dispatch)return TegraGLDObjects::BadAddress;
    TegraGLDObjects::ContextDispatch table;
    for(unsigned i=0;i<26;++i)table.callbacks[i]=(uintptr_t)&contextStateNoop;
    table.callbacks[1]=(uintptr_t)&TegraGLDObjects::clearFramebuffer;
    for(unsigned i=14;i<18;++i)table.callbacks[i]=0;
    table.callbacks[21]=(uintptr_t)&TegraGLDObjects::allocatePrimitiveVertices;
    table.callbacks[22]=(uintptr_t)&TegraGLDObjects::submitPrimitiveVertices;
    table.callbacks[25]=(uintptr_t)&contextDrawFallback;
    memcpy(dispatch,&table,sizeof(table));
    return TegraGLDObjects::Success;
}
uint32_t gldUpdateDispatch(void *context,void *dispatch,void *dirtyState) {
    uint32_t flags=TegraGLDObjects::updateDispatch(context,dispatch,dirtyState);
    if(flags)gldPopulateContextDispatch(context,dispatch);
    return flags;
}
uint32_t gldUpdateReadFramebuffer(void *context,uint32_t flags) {
    return TegraGLDObjects::updateFramebuffer(context,flags,false);
}
uint32_t gldUpdateDrawFramebuffer(void *context,uint32_t flags) {
    return TegraGLDObjects::updateFramebuffer(context,flags,true);
}
int gldCreateDevice(void **output,uint32_t mask,void *state) {
    return TegraGLDObjects::createDevice(output,mask,state);
}
int gldDestroyDevice(void *device) { return TegraGLDObjects::destroyDevice(device); }
const char *gldGetDeviceString(void *device,uint32_t selector) {
    return TegraGLDObjects::deviceString(device,selector);
}
int gldChoosePixelFormat(void **output,const int32_t *attributes) {
    return TegraGLDObjects::choosePixelFormat(output,attributes);
}
int gldDestroyPixelFormat(void *format) { return TegraGLDObjects::destroyPixelFormat(format); }
int gldCreateShareGroup(void *device,void **output,void *state) {
    return TegraGLDObjects::createShared(device,output,state);
}
int gldDestroyShareGroup(void *shared) { return TegraGLDObjects::destroyShared(shared); }
int gldCreateProgram(void *shared,void **output,uint32_t word0,uint32_t word1) {
    return TegraGLDObjects::createProgram(shared,output,word0,word1);
}
int gldDestroyProgram(void *shared,void *program) {
    return TegraGLDObjects::destroyProgram(shared,program);
}
int gldCreatePipelineProgram(void *shared,void **output,const void *descriptor,void *state) {
    return TegraGLDObjects::createPipeline(shared,output,descriptor,state);
}
int gldDestroyPipelineProgram(void *shared,void *pipeline) {
    return TegraGLDObjects::destroyPipeline(shared,pipeline);
}
int gldModifyPipelineProgram(void *shared,void *pipeline,uint32_t flags) {
    return TegraGLDObjects::modifyPipeline(shared,pipeline,flags);
}
// GLEngine supplies four register arguments plus common/private state on
// the stack; GPUSupport stores the latter at context+c and context+14.
int gldCreateContext(void *shared,void **output,const void *pixel,void *state,
                     void *common,void *privateState) {
    return TegraGLDObjects::createContext(shared,output,pixel,state,common,privateState);
}
int gldDestroyContext(void *context) { return TegraGLDObjects::destroyContext(context); }
// Native GLI passes five words (the last on the stack). Mercury rejects
// this CGL drawable operation with BadOperation, including detach/query;
// iOS renderbufferStorage/present uses GLI's view callbacks instead.
int gldAttachDrawable(void *context,uint32_t kind,void *drawable,uint32_t options,void *output) {
    (void)context;(void)kind;(void)drawable;(void)options;(void)output;
    return TegraGLDObjects::BadOperation;
}
int gldCreateTexture(void *shared,void **output,const void *descriptor,void *state) {
    return TegraGLDObjects::createTexture(shared,output,descriptor,state);
}
int gldDestroyTexture(void *shared,void *texture) { return TegraGLDObjects::destroyTexture(shared,texture); }
int gldCreateSampler(void *shared,void **output,const void *descriptor,void *state) {
    return TegraGLDObjects::createSampler(shared,output,descriptor,state);
}
int gldDestroySampler(void *shared,void *sampler) { return TegraGLDObjects::destroySampler(shared,sampler); }
int gldCreateFramebuffer(void *shared,void **output,const void *descriptor,void *state) {
    return TegraGLDObjects::createFramebuffer(shared,output,descriptor,state);
}
int gldDestroyFramebuffer(void *shared,void *framebuffer) { return TegraGLDObjects::destroyFramebuffer(shared,framebuffer); }
// These native entries return BOOL, not the GLD error domain. A positive error
// code would falsely acknowledge residency/load before image backing exists.
int gldLoadTexture(void *shared,void *texture) { return TegraGLDObjects::loadTexture(shared,texture); }
int gldLoadFramebuffer(void *shared,void *framebuffer) {
    return TegraGLDObjects::loadFramebuffer(shared,framebuffer);
}
int gldIsTextureResident(void *shared,void *texture) { return TegraGLDObjects::isTextureResident(shared,texture); }
int gldModifyTexture(void *shared,void *texture,uint32_t flags) {
    return TegraGLDObjects::modifyTexture(shared,texture,flags);
}
void gldPresentFramebufferData(void *context,uint32_t flags) {
    TegraGLDObjects::presentFramebufferData(context,flags);
}


/*
 * libGFXShared initializes the library, then resolves its 122-entry table.
 * These entries refuse operations whose Apple/Tegra mapping is incomplete:
 * AAPCS register/stack arguments are accepted by the variadic boundary and
 * the operation is rejected until its Apple call site and Tegra mapping are
 * implemented. Symbol presence alone does not establish call compatibility
 * or make rendering available.
 */
#define TEGRA_GLD_UNSUPPORTED(name) int name(...) { return Unsupported; }
int gldPopulateRendererInfo(void *device,TegraGLDObjects::RendererInfo *output) {
    return TegraGLDObjects::populateRendererInfo(device,output);
}
TEGRA_GLD_UNSUPPORTED(gldCreateDevicePartitionGroup)
TEGRA_GLD_UNSUPPORTED(gldDestroyDevicePartitionGroup)
TEGRA_GLD_UNSUPPORTED(gldCreateDevicePartition)
TEGRA_GLD_UNSUPPORTED(gldDestroyDevicePartition)
TEGRA_GLD_UNSUPPORTED(gldGetDevicePartitionInfo)
uint32_t gldReclaimContext(void *context) { return TegraGLDObjects::reclaimContext(context); }
uint32_t gldGetError(void *context) { return TegraGLDObjects::getError(context); }
int gldSetInteger(void *context,uint32_t selector,const int32_t *values) {
    return TegraGLDObjects::setInteger(context,selector,values);
}
int gldGetInteger(void *context,uint32_t selector,int32_t *values) {
    return TegraGLDObjects::getInteger(context,selector,values);
}
void gldClearFramebufferData(void *context,uint32_t buffers,const uint32_t *values) {
    TegraGLDObjects::clearFramebufferData(context,buffers,values);
}
int gldBlitFramebufferData(void *context,int32_t sourceX,int32_t sourceY,int32_t width,int32_t height,
    float destinationX,float destinationY,float scaleX,float scaleY,uint32_t mask,uint32_t filter,uint32_t flags) {
    return TegraGLDObjects::blitFramebuffer(context,sourceX,sourceY,width,height,
        destinationX,destinationY,scaleX,scaleY,mask,filter,flags);
}
int gldReadFramebufferData(void *context,int32_t x,int32_t y,int32_t width,int32_t height,
    uint32_t format,uint32_t type,void *output,uint32_t flags,void *buffer) {
    return TegraGLDObjects::readFramebufferPixels(context,x,y,width,height,format,type,output,flags,buffer);
}
uint32_t gldFlushContext(void *context) { return TegraGLDObjects::flushContext(context); }
int gldFlushObject(void *context,uint32_t kind,uint32_t flags,void *image) {
    return TegraGLDObjects::flushObject(context,kind,flags,image);
}
uint32_t gldFinishContext(void *context) { return TegraGLDObjects::finishContext(context); }
uint32_t gldWaitForContext(void *context) { return TegraGLDObjects::waitContext(context); }
int gldTestObject(void *context,uint32_t kind,uint32_t flags,void *image) {
    return TegraGLDObjects::testObject(context,kind,flags,image);
}
int gldFinishObject(void *context,uint32_t kind,uint32_t flags,void *image) {
    return TegraGLDObjects::finishObject(context,kind,flags,image);
}
int gldWaitForObject(void *shared,uint32_t kind,uint32_t flags,void *buffer) {
    return TegraGLDObjects::waitObject(shared,kind,flags,buffer);
}
int gldGenerateTexMipmaps(void *context,void *texture,uint32_t face,uint32_t flags) {
    return TegraGLDObjects::generateTextureMipmaps(context,texture,face,flags);
}
void gldUnbindTexture(void *context,void *texture) { TegraGLDObjects::unbindTexture(context,texture); }
void gldReclaimTexture(void *shared,void *texture) { TegraGLDObjects::reclaimTexture(shared,texture); }
int gldCopyTexSubImage(void *context,void *texture,uint32_t face,uint32_t level,
    int32_t x,int32_t y,int32_t z,int32_t sourceX,int32_t sourceY,
    int32_t width,int32_t height,uint32_t flags) {
    if(TegraGLDObjects::copyTextureSubImage(context,texture,face,level,x,y,z,
        sourceX,sourceY,width,height,flags))return 1;
    // A known unsupported/unaccepted copy keeps GLE's original fallback,
    // including restoring a partially overwritten GPU-written CPU texture.
    return TegraGLDObjects::modifyTextureSubImage(context,texture,level,face,x,y,z,width,height,1);
}
int gldModifyTexSubImage(void *context,void *texture,uint32_t face,uint32_t level,
    int32_t x,int32_t y,int32_t z,int32_t width,int32_t height,int32_t depth,
    uint32_t format,uint32_t type,const void *data,uint32_t sourceAux,
    void *sourceBuffer,uint32_t storageHint) {
    if(TegraGLDObjects::uploadTextureSubImage(context,texture,face,level,x,y,z,width,height,depth,
        format,type,data,sourceAux,sourceBuffer,storageHint))return 1;
    // BOOL0 preserves GLE's CPU-storage fallback, including readback before
    // a partial overwrite of a GPU-written level. No upload is claimed.
    return TegraGLDObjects::modifyTextureSubImage(context,texture,level,face,x,y,z,width,height,depth);
}
int gldGetTextureLevelInfo(void *owner,void *texture,uint32_t face,uint32_t level,
    uint32_t selector,int32_t *value) {
    return TegraGLDObjects::textureLevelInfo(owner,texture,face,level,selector,value);
}
int gldRestoreTextureData(void *shared,void *texture,uint32_t face,uint32_t level) {
    return TegraGLDObjects::restoreTexture(shared,texture,face,level);
}
int gldCopyTextureData(void *context,void *destination,uint32_t destinationFace,uint32_t destinationLevel,
    void *source,uint32_t sourceFace,uint32_t sourceLevel,uint32_t flags) {
    return TegraGLDObjects::copyTextureData(context,destination,destinationFace,destinationLevel,
        source,sourceFace,sourceLevel,flags);
}
int gldCreateBuffer(void *shared,void **output,const void *descriptor,void *state) {
    return TegraGLDObjects::createBuffer(shared,output,descriptor,state);
}
int gldBufferSubData(void *context,void *buffer,int32_t offset,int32_t size,const void *data) {
    return TegraGLDObjects::bufferSubData(context,buffer,offset,size,data);
}
int gldCopyBufferSubData(void *owner,void *source,void *destination,...) {
    // Remaining offset/size words belong to the native fallback. There is
    // no accelerated copy here, so do not infer or dereference their layout.
    return TegraGLDObjects::copyBufferSubData(owner,source,destination);
}
int gldLoadBuffer(void *owner,void *buffer,...) { return TegraGLDObjects::loadBuffer(owner,buffer); }
void gldRestoreBufferData(void *owner,void *buffer,...) { TegraGLDObjects::restoreBufferData(owner,buffer); }
void gldUnbindBuffer(void *context,void *buffer) { TegraGLDObjects::unbindBuffer(context,buffer); }
void gldReclaimBuffer(void *shared,void *buffer) { TegraGLDObjects::reclaimBuffer(shared,buffer); }
int gldDestroyBuffer(void *shared,void *buffer) { return TegraGLDObjects::destroyBuffer(shared,buffer); }
TEGRA_GLD_UNSUPPORTED(gldGetMemoryPlugin)
TEGRA_GLD_UNSUPPORTED(gldSetMemoryPlugin)
TEGRA_GLD_UNSUPPORTED(gldTestMemoryPlugin)
TEGRA_GLD_UNSUPPORTED(gldFlushMemoryPlugin)
TEGRA_GLD_UNSUPPORTED(gldDestroyMemoryPlugin)
void gldUnbindFramebuffer(void *context,void *framebuffer) { TegraGLDObjects::unbindFramebuffer(context,framebuffer); }
void gldDiscardFramebuffer(void *context,void *framebuffer,int32_t count,const uint32_t *attachments) {
    TegraGLDObjects::discardFramebuffer(context,framebuffer,count,attachments);
}
void gldReclaimFramebuffer(void *shared,void *framebuffer) { TegraGLDObjects::reclaimFramebuffer(shared,framebuffer); }
int gldGetPipelineProgramInfo(void *context,void *pipeline,uint32_t request,uint32_t *info) {
    return TegraGLDObjects::pipelineProgramInfo(context,pipeline,request,info);
}
void gldUnbindPipelineProgram(void *context,void *pipeline) { TegraGLDObjects::unbindPipeline(context,pipeline); }
int gldCreateVertexArray(void *shared,void **output,const void *descriptor,void *state) {
    return TegraGLDObjects::createVertexArray(shared,output,descriptor,state);
}
int gldModifyVertexArray(void *owner,void *array,uint32_t flags) {
    return TegraGLDObjects::modifyVertexArray(owner,array,flags);
}
int gldFlushVertexArray(void *owner,void *array,void *memory,void *buffer,uint32_t flags) {
    return TegraGLDObjects::flushVertexArray(owner,array,memory,buffer,flags);
}
void gldUnbindVertexArray(void *context,void *array) { TegraGLDObjects::unbindVertexArray(context,array); }
void gldReclaimVertexArray(void *shared,void *array) { TegraGLDObjects::reclaimVertexArray(shared,array); }
int gldDestroyVertexArray(void *shared,void *array) { return TegraGLDObjects::destroyVertexArray(shared,array); }
int gldCreateFence(void *shared,void **output) { return TegraGLDObjects::createFence(shared,output); }
void gldSetFenceOnContext(void *context,void *fence) { TegraGLDObjects::setFenceOnContext(context,fence); }
TEGRA_GLD_UNSUPPORTED(gldSetFenceOnQueue)
void gldClearFence(void *owner,void *fence) { TegraGLDObjects::clearFence(owner,fence); }
TEGRA_GLD_UNSUPPORTED(gldFlushFenceOnQueue)
TEGRA_GLD_UNSUPPORTED(gldFinishFenceOnQueue)
void gldWaitForFenceOnContext(void *context,void *fence) { TegraGLDObjects::waitForFenceOnContext(context,fence); }
TEGRA_GLD_UNSUPPORTED(gldWaitForFenceOnQueue)
uint32_t gldGetFenceStatus(void *owner,void *fence) { return TegraGLDObjects::getFenceStatus(owner,fence); }
TEGRA_GLD_UNSUPPORTED(gldGetFenceProfilingInfo)
int gldDestroyFence(void *shared,void *fence) { return TegraGLDObjects::destroyFence(shared,fence); }
TEGRA_GLD_UNSUPPORTED(gldCreateQuery)
TEGRA_GLD_UNSUPPORTED(gldModifyQuery)
TEGRA_GLD_UNSUPPORTED(gldGetQueryInfo)
TEGRA_GLD_UNSUPPORTED(gldDestroyQuery)
TEGRA_GLD_UNSUPPORTED(gldObjectPurgeable)
TEGRA_GLD_UNSUPPORTED(gldObjectUnpurgeable)
TEGRA_GLD_UNSUPPORTED(gldCreateComputeContext)
TEGRA_GLD_UNSUPPORTED(gldDestroyComputeContext)
TEGRA_GLD_UNSUPPORTED(gldCreateQueue)
TEGRA_GLD_UNSUPPORTED(gldDestroyQueue)
TEGRA_GLD_UNSUPPORTED(gldFlushQueue)
TEGRA_GLD_UNSUPPORTED(gldFinishQueue)
TEGRA_GLD_UNSUPPORTED(gldCreateComputeModule)
TEGRA_GLD_UNSUPPORTED(gldDestroyComputeModule)
TEGRA_GLD_UNSUPPORTED(gldCompileComputeModule)
TEGRA_GLD_UNSUPPORTED(gldLinkComputeModules)
TEGRA_GLD_UNSUPPORTED(gldCreateComputeProgram)
TEGRA_GLD_UNSUPPORTED(gldDestroyComputeProgram)
TEGRA_GLD_UNSUPPORTED(gldLinkComputeProgram)
TEGRA_GLD_UNSUPPORTED(gldWriteComputeProgramBinary)
TEGRA_GLD_UNSUPPORTED(gldCreateKernel)
TEGRA_GLD_UNSUPPORTED(gldDestroyKernel)
TEGRA_GLD_UNSUPPORTED(gldExecuteKernel)
TEGRA_GLD_UNSUPPORTED(gldExecuteNativeKernel)
TEGRA_GLD_UNSUPPORTED(gldCopyBufferDataWithQueue)
TEGRA_GLD_UNSUPPORTED(gldCopyTextureDataWithQueue)
TEGRA_GLD_UNSUPPORTED(gldCopyBufferDataToTextureWithQueue)
TEGRA_GLD_UNSUPPORTED(gldCopyTextureDataToBufferWithQueue)
#undef TEGRA_GLD_UNSUPPORTED
}
