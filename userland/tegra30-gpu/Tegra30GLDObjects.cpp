/* SPDX-License-Identifier: BSD-2-Clause
 * Apple GLD lifecycle, recovered from 10B329 GPUSupport/GLEngine call sites.
 * All objects are Tegra-private: no SGX layout or GPU command is interpreted.
 */
#include "Tegra30GLDObjects.h"
#include "Tegra30GLDFrameScratch.h"
#include "Tegra30GLDBatch.h"
#include "Tegra30ProgramCatalog.h"
#include "Tegra30GLDProfile.h"
#include "Tegra30ByteEquality.h"
#include "Tegra30TextureLayout.h"
#include "Tegra30GLDVertexData.h"
#include "Tegra30GLDRaster.h"
#include "Tegra30RenderProgram.h"
#include "Tegra30GLDTransport.h"
#include "Tegra30GLDPixelFormat.h"
#include <pthread.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
namespace TegraGLDObjects {
namespace {
uint32_t traceFailure(const char *stage,uint32_t status,uint32_t a=0,uint32_t b=0,uint32_t c=0,uint32_t d=0) {
    static unsigned failures;
    if(failures++<48)fprintf(stderr,"[tegra-gld] failure=%s status=%u detail=%x,%x,%x,%x\n",stage,status,a,b,c,d);
    return status;
}
enum Kind { DeviceKind,SharedKind,ContextKind,ProgramKind,PipelineKind,PixelFormatKind,
            TextureKind,SamplerKind,FramebufferKind,VertexArrayKind,BufferKind,FenceKind };
struct ProgramCode {
    TegraGLDShader::Program vertex,fragment;
    uint64_t id;ProgramCode *next;
};
struct MipBacking {
    TegraGLDImage::Binding image;
    TegraGLDImage::CpuMipChain snapshot;
    TegraRender::ImageResource resource;
    bool current;
};
struct Object {
    Object *next,*parent,*hashNext,*descriptorNext,*fenceNext,*cpuTextureNext;
    struct TextureBinding {Object *texture,*sampler;uint32_t address;};
    TextureBinding textureBindings[16];
    Kind kind;
    unsigned children;
    void *state;
    const void *descriptor;
    void *common,*privateState;
    uint32_t connection;
    uint32_t words[2];
    TegraGLDPixelFormat::Format format;
    TegraGLDImage::Binding image;
    TegraGLDImage::CpuImage cpuSnapshot;
    MipBacking *mips;
    bool cpuImage,cpuDirty,colorRenderbuffer,auxiliaryImage,gpuWritten,cpuTextureTracked;
    TegraGLDImage::Attachment attachmentSnapshot;
    TegraRender::ImageResource resource;
    uint32_t resourceRoles;
    bool resourcesUncertain;
    bool quadPending,quadUncertain,finishing;
    uint32_t quadFence;
    Object *fenceContext;
    uint32_t fenceValue;
    bool fenceSignaled;
    uint32_t driverError; // GL enum, owned separately from GLEngine error state
    void *nativeVertices;
    uint8_t nativeDescriptor[136];
    uint32_t nativeDescriptorBytes,nativeStride,nativeMode,nativeCapacity;
    bool nativeAllocated,nativeAccepted;
    uint32_t nativeFormat[17];
    TegraGLDShader::Program *compiledStage;
    void *compiledSource;
    size_t compiledSourceBytes;
    TegraGLDShader::Descriptor compiledDescriptor;
    TegraGLDShader::Runtime compiledRuntime;
    int compiledResult;
    bool compiledNativeRuntime;
    ProgramCode *programCodes;
    struct ProgramCodeHint {uint64_t generation,id;} programCodeHints[4];
    unsigned programCodeCount;
    bool programCatalogDisabled;
};
struct Library {
    TegraGLDTransport::Device transport;
    uint64_t config[5];
    Object *objects;
    Object *objectBuckets[256],*descriptorBuckets[256],*fences,*cpuTextures;
    TegraGLD::FrameScratch frameScratch;
    TegraGLD::ProgramBatch nativeBatch;
    Object *batchContext;
    void *opaque[2];
    uint32_t mask,flags;
    bool active,terminating;
};
Library library={};
// Pure owned code/data templates, protected by the same registry mutex as
// draws. They retain no GL objects, borrowed descriptors or kernel leases.
TegraGPUProgram::PreparedUpload drawPrograms[4];
uint64_t drawProgramGenerations[4]={1,1,1,1};
uint64_t validatedProgramGeneration(unsigned slot,bool reused) {
    // A hit follows PreparedUpload's exact owned-code comparison and current
    // uniform validation. A miss invalidates every context's hint for this
    // slot, even when a later vertex/resource check rejects the draw.
    uint64_t &generation=drawProgramGenerations[slot];
    if(!reused && generation!=~uint64_t(0))++generation;
    return generation;
}
TegraGLDVertexData::LayoutCache packedLayouts;
pthread_mutex_t mutex=PTHREAD_MUTEX_INITIALIZER;
uint32_t flushNativeBatch();
struct Lock {
    // Most GLD entries are ordering/lifetime boundaries. Only entries that
    // operate on copied producer state may preserve collected native draws.
    explicit Lock(bool producer=false){pthread_mutex_lock(&mutex);if(!producer)flushNativeBatch();}
    ~Lock(){pthread_mutex_unlock(&mutex);}
    void unlock(){pthread_mutex_unlock(&mutex);}
    void relock(){pthread_mutex_lock(&mutex);}
private:
    Lock(const Lock &);
    Lock &operator=(const Lock &);
};
unsigned objectBucket(const void *p) {
    uintptr_t value=(uintptr_t)p;
    // Mix aligned allocations across buckets, including host verifier pointers.
    value^=value>>12;value^=value>>20;
    return (unsigned)((value>>4)*0x9e3779b9U)>>24;
}
Object *lookup(void *p,Kind kind) {
    // Never dereference the caller's handle. The registry remains the sole
    // authority for kind and lifetime, now without a full list walk per draw.
    for(Object *o=library.objectBuckets[objectBucket(p)];o;o=o->hashNext)
        if(o==p && o->kind==kind)return o;
    return 0;
}
Object *lookupWire(uint32_t handle,Kind kind) {
    // The borrowed engine state is ARM32 even in the host verifier. Never
    // truncate a native pointer or accept an arbitrary unregistered handle.
    return lookup((void *)(uintptr_t)handle,kind);
}
void registerDescriptor(Object *o,const void *descriptor) {
    o->descriptor=descriptor;
    if(!descriptor)return;
    unsigned bucket=objectBucket(descriptor);
    o->descriptorNext=library.descriptorBuckets[bucket];library.descriptorBuckets[bucket]=o;
}
Object *lookupDescriptor(Object *parent,Kind kind,const void *descriptor,void *state) {
    // The descriptor is only an index key until a live registered object
    // establishes both its native state association and owning share.
    for(Object *o=library.descriptorBuckets[objectBucket(descriptor)];o;o=o->descriptorNext)
        if(o->kind==kind && o->parent==parent && o->descriptor==descriptor && o->state==state)return o;
    return 0;
}
bool accepting(){return library.active && !library.terminating;}
Object *fenceOwner(void *owner) {
    Object *shared=lookup(owner,SharedKind);if(shared)return shared;
    Object *context=lookup(owner,ContextKind);return context?context->parent:0;
}
void clearFenceBinding(Object *fence) {
    if(fence->fenceContext)--fence->fenceContext->children;
    fence->fenceContext=0;fence->fenceValue=0;fence->fenceSignaled=true;
}
void completeContext(Object *context) {
    context->quadPending=false;
    // Called only after a successful kernel finish, including output cache
    // synchronization. Future submissions must not reset these older fences.
    for(Object *fence=library.fences;fence;fence=fence->fenceNext)
        if(fence->fenceContext==context)clearFenceBinding(fence);
}
uint32_t flushNativeBatch() {
    using namespace TegraRender;
    TegraGLD::ProgramBatch &batch=library.nativeBatch;
    Object *o=library.batchContext;
    if(!batch.count)return Success;
    TegraGLDTransport::Session session={o->parent->connection,o->connection,0};
    Receipt receipt={};uint32_t result=Busy;
    // Busy explicitly means the entire batch was rejected before admission.
    // Flush/poll the previous GPU owner, then retry these unchanged records.
    // Registry serialization retains every resource identity during this
    // short admission wait. All other errors are final and never replayed.
    for(unsigned attempt=0;attempt<1000;++attempt) {
        result=TegraGLDTransport::submitPackedProgramBatch(&session,batch.storage,batch.bytes,&receipt);
        if(result!=Busy)break;
        uint32_t barrier=TegraGLDTransport::surfaceBarrier(session.shared);
        if(barrier!=Success && barrier!=Pending){result=barrier;break;}
        if(attempt>=8)usleep(1000);
    }
    batch.reset();library.batchContext=0;
    if(result==Success){o->quadPending=true;o->quadFence=receipt.fence;}
    else {
        // Locally accepted draws failed as a group. Keep GL's failure latch;
        // uncertain transport replies may still own real kernel work.
        if(!o->driverError)o->driverError=result==NoMemory?0x505:0x502;
        o->quadUncertain=true;
        traceFailure("native batch",result);
    }
    return result;
}
uint64_t rememberProgramCode(Object *o,unsigned slot,uint64_t generation,uint64_t id) {
    if(slot<4 && generation!=~uint64_t(0)) {
        o->programCodeHints[slot].generation=generation;o->programCodeHints[slot].id=id;
    }
    return id;
}
uint64_t nativeProgramCode(Object *o,const TegraRender::ProgramFrame &frame,unsigned slot,uint64_t generation) {
    // Only the already validated immutable code reaches this path under the
    // registry mutex. Context-owned IDs never escape to a different context;
    // saturated generations fall back to exact comparison permanently.
    if(slot<4 && generation!=~uint64_t(0) && o->programCodeHints[slot].generation==generation &&
       o->programCodeHints[slot].id)return o->programCodeHints[slot].id;
    ProgramCode **link=&o->programCodes;
    while(*link) {
        ProgramCode *entry=*link;
        if(TegraGPUProgram::sameCode(frame.vertex,frame.fragment,entry->vertex,entry->fragment)) {
            *link=entry->next;entry->next=o->programCodes;o->programCodes=entry;
            return rememberProgramCode(o,slot,generation,entry->id);
        }
        link=&entry->next;
    }
    if(o->programCatalogDisabled || o->programCodeCount==TegraRender::ProgramCatalogLimit)return 0;
    ProgramCode *entry=(ProgramCode *)calloc(1,sizeof(ProgramCode));if(!entry)return 0;
    TegraGLDTransport::Session session={o->parent->connection,o->connection,0};
    const uint32_t result=TegraGLDTransport::registerProgramCode(&session,frame,&entry->id);
    if(result || !TegraGLDShader::copyActiveProgram(frame.vertex,entry->vertex) ||
       !TegraGLDShader::copyActiveProgram(frame.fragment,entry->fragment)) {
        free(entry);o->programCatalogDisabled=true;return 0;
    }
    entry->next=o->programCodes;o->programCodes=entry;++o->programCodeCount;
    return rememberProgramCode(o,slot,generation,entry->id);
}
uint32_t collectNativeProgram(Object *o,TegraRender::ProgramFrame &frame,unsigned slot,uint64_t generation,
                              uint32_t attributeMask,bool premultipliedSourceOver=false) {
    using namespace TegraRender;
    if(library.nativeBatch.count && library.batchContext!=o) {
        uint32_t result=flushNativeBatch();if(result)return result;
    }
    if(o->quadUncertain)return Error;
    const uint64_t code=nativeProgramCode(o,frame,slot,generation);
    uint32_t result=library.nativeBatch.appendNative(frame,code,attributeMask,premultipliedSourceOver);
    if(result==Busy) {
        result=flushNativeBatch();if(result)return result;
        result=library.nativeBatch.appendNative(frame,code,attributeMask,premultipliedSourceOver);
    }
    // A dense dynamic record can exceed the compact wire bound. Its complete
    // legacy snapshot remains valid; flush a prior catalog group before it.
    if(result==BadArgument && code) {
        if(library.nativeBatch.count){result=flushNativeBatch();if(result)return result;}
        result=library.nativeBatch.append(frame);
    }
    if(result)return result;
    library.batchContext=o;o->quadPending=true;
    // The wire limit counts encoded records. An appended draw that extends
    // the existing record does not consume a slot or require an early IPC.
    return library.nativeBatch.count==ProgramBatchDrawLimit?flushNativeBatch():Success;
}
unsigned contextFenceBindings(Object *context) {
    unsigned count=0;
    for(Object *fence=library.fences;fence;fence=fence->fenceNext)
        if(fence->fenceContext==context)++count;
    return count;
}
Object *allocate(Kind kind,Object *parent,void *state) {
    Object *o=(Object *)calloc(1,sizeof(Object));if(!o)return 0;
    o->kind=kind;o->parent=parent;o->state=state;
    o->next=library.objects;library.objects=o;
    unsigned bucket=objectBucket(o);o->hashNext=library.objectBuckets[bucket];library.objectBuckets[bucket]=o;
    if(kind==FenceKind){o->fenceNext=library.fences;library.fences=o;}
    if(parent)++parent->children;
    return o;
}
void finishTermination() {
    if(!library.active || !library.terminating || library.objects)return;
    TegraGLDTransport::close(&library.transport);
    library.frameScratch.clear();
    library.nativeBatch.clear();
    memset(&library,0,sizeof(library));
}
void invalidateStage(Object *o) {
    free(o->compiledStage);free(o->compiledSource);
    o->compiledStage=0;o->compiledSource=0;o->compiledSourceBytes=0;o->compiledResult=Success;
    memset(&o->compiledDescriptor,0,sizeof(o->compiledDescriptor));
    memset(&o->compiledRuntime,0,sizeof(o->compiledRuntime));o->compiledNativeRuntime=false;
}
void releaseMipBacking(Object *o) {
    if(!o->mips)return;
    if(o->mips->resource.resource && !o->parent->resourcesUncertain &&
       TegraGLDTransport::releaseImage(o->parent->connection,o->mips->resource.resource))
        o->parent->resourcesUncertain=true;
    TegraGLDImage::release(o->mips->image);
    free(o->mips);o->mips=0;
}
void dispose(Object *o) {
    Object **link=&library.objects;
    while(*link && *link!=o)link=&(*link)->next;
    if(*link!=o)return;
    *link=o->next;
    link=&library.objectBuckets[objectBucket(o)];
    while(*link && *link!=o)link=&(*link)->hashNext;
    if(*link==o)*link=o->hashNext;
    if(o->descriptor) {
        link=&library.descriptorBuckets[objectBucket(o->descriptor)];
        while(*link && *link!=o)link=&(*link)->descriptorNext;
        if(*link==o)*link=o->descriptorNext;
    }
    if(o->kind==FenceKind) {
        link=&library.fences;
        while(*link && *link!=o)link=&(*link)->fenceNext;
        if(*link==o)*link=o->fenceNext;
    }
    if(o->cpuTextureTracked) {
        link=&library.cpuTextures;
        while(*link && *link!=o)link=&(*link)->cpuTextureNext;
        if(*link==o)*link=o->cpuTextureNext;
    }
    if(o->parent)--o->parent->children;
    releaseMipBacking(o);
    if(o->resource.resource && o->parent && !o->parent->resourcesUncertain &&
       TegraGLDTransport::releaseImage(o->parent->connection,o->resource.resource))
        o->parent->resourcesUncertain=true; // share close owns final cleanup
    TegraGLDImage::release(o->image);
    if(o->nativeVertices)free(o->nativeVertices);
    invalidateStage(o);
    while(o->programCodes){ProgramCode *next=o->programCodes->next;free(o->programCodes);o->programCodes=next;}
    free(o);finishTermination();
}
bool deviceInfo(const TegraGraphics::DeviceInfo &i) {
    if(i.countersAddress>0xffffffffULL || i.eventsAddress>0xffffffffULL ||
       i.resourcePrivateBytes>TegraGraphics::MaxResourcePrivateBytes || i.counterCount!=1 ||
       i.counterOffsets[0])return false;
    TegraGraphics::DeviceInfo expected;
    if(!TegraGraphics::singleCounterInfo(expected,(uint32_t)i.countersAddress,(uint32_t)i.eventsAddress))return false;
    return memcmp(i.eventTestSymbol,expected.eventTestSymbol,sizeof(i.eventTestSymbol))==0;
}
void capabilityHalf(uint8_t *p,unsigned offset,uint16_t value) {memcpy(p+offset,&value,2);}
void capabilityWord(uint8_t *p,unsigned offset,uint32_t value) {memcpy(p+offset,&value,4);}
void initializeContextLimits(void *state) {
    uint8_t *p=(uint8_t *)state;
    // Current ARMv7 public glGetIntegerv and gleSetResource independently
    // establish these offsets/units. Preserve unrelated GLE seed stores;
    // never copy a complete SGX capability blob or its extension masks.
    capabilityWord(p,8,TegraGLDImage::MaxDimension);
    capabilityWord(p,12,TegraGLDImage::MaxDimension);
    p[0x19]=p[0x1a]=1; // one draw buffer / color attachment
    p[0x2c]=1;p[0x2d]=p[0x2e]=p[0x2f]=p[0x30]=0;
    memset(p+0x32,0,14);p[0x32]=32;
    for(unsigned i=0;i<4;++i)p[0x34+i]=8; // selected linear RGBA8; no depth/stencil
    p[0x59]=p[0x65]=1;p[0x67]=1; // native generic TCL and implemented slot25 clear callback
    capabilityHalf(p,0x96,NativeTextureUnits);capabilityHalf(p,0x98,0);
    capabilityHalf(p,0x9c,TegraGLDImage::MaxDimension);
    capabilityHalf(p,0xa0,0);capabilityHalf(p,0xa2,0);capabilityHalf(p,0xa4,0);
    p[0xab]=NativeTextureUnits; // the same 8 units seeded by GLE before creation
    capabilityHalf(p,0x148,TegraGLDFragment::MaxUniforms);
    capabilityWord(p,0x154,4*TegraGLDVertex::MaxParameters);
    capabilityWord(p,0x1bc,4*TegraGLDFragment::MaxAttributes);
    memset(p+0x218,0,8); // context-owned native packing formats published on draw
    memset(p+0x220,0,20); // no unimplemented GL extension bits
    // Fragment storage currently holds only eight vec4s. These internal
    // limits support native compilation of our UI programs, not an ES2
    // conformance claim. API version/extension advertisement is separate.
}
int createImage(Kind kind,void *shared,void **output,const void *descriptor,void *state) {
    Lock lock;Object *parent=lookup(shared,SharedKind);
    if(!output)return BadAddress;
    if(!accepting())return BadCodeModule;
    if(!parent)return BadValue;
    Object *o=allocate(kind,parent,state);if(!o)return BadAlloc;
    registerDescriptor(o,descriptor);*output=o;return Success;
}
int destroyImage(Kind kind,void *shared,void *image) {
    Lock lock;Object *parent=lookup(shared,SharedKind),*o=lookup(image,kind);
    if(!parent || !o || o->parent!=parent)return BadValue;
    if(o->children)return BadState;
    dispose(o);return Success;
}
Object *imageOwner(void *owner) {
    Object *shared=lookup(owner,SharedKind);
    if(shared)return shared;
    Object *context=lookup(owner,ContextKind);
    return context && !context->finishing && !context->quadUncertain?context->parent:0;
}
void reclaimImageLocked(Kind kind,Object *parent,Object *o) {
    if(!accepting() || !parent || !parent->connection || !o || o->kind!=kind || o->parent!=parent ||
       o->children || parent->resourcesUncertain)return;
    // Buffer and VA objects own identity/borrowed CPU state only. Native
    // Mercury reclaim entries for them are void no-ops. Never free GLE data.
    if(kind==BufferKind || kind==VertexArrayKind)return;
    if((kind!=TextureKind && kind!=FramebufferKind) || !o->state)return;
    releaseMipBacking(o);
    if(parent->resourcesUncertain)return;
    if(o->gpuWritten)return; // retain the only current pixels until readback
    if(o->auxiliaryImage) {
        uint16_t storage;memcpy(&storage,(const uint8_t *)o->descriptor+TegraGLDImage::DescriptorBytes+10,2);
        if(storage==0x6000)return; // no CPU copy exists for a GPU-current attachment
    }
    if(o->cpuImage) {
        // Retain the only recoverable copy if GLE has not yet restored a
        // complete CPU bitmap. The restore callback can use this backing.
        TegraGLDImage::CpuImage cpu;
        if(!TegraGLDImage::decodeCpu(o->descriptor,TegraGLDImage::CpuDescriptorBytes,cpu) ||
           cpu.width!=o->cpuSnapshot.width || cpu.height!=o->cpuSnapshot.height ||
           cpu.format!=o->cpuSnapshot.format || cpu.type!=o->cpuSnapshot.type)return;
    }
    if(o->resource.resource) {
        // Pool release removes future admission, while accepted jobs keep
        // independent leases/pins until their actual fence retirement.
        if(TegraGLDTransport::releaseImage(parent->connection,o->resource.resource)) {
            parent->resourcesUncertain=true;return;
        }
    }
    memset(&o->resource,0,sizeof(o->resource));o->resourceRoles=0;
    o->cpuImage=false;o->cpuDirty=false;o->colorRenderbuffer=false;o->auxiliaryImage=false;o->gpuWritten=false;
    memset(&o->cpuSnapshot,0,sizeof(o->cpuSnapshot));memset(&o->attachmentSnapshot,0,sizeof(o->attachmentSnapshot));
    TegraGLDImage::release(o->image);
    if(kind==TextureKind)((uint8_t *)o->state)[0x10]|=0xf;
    else {
        // The FBO retains its native attachment handles. Reload must obtain
        // a new authorized target resource before completeness is restored.
        ((uint8_t *)o->state)[0x28]=1;((uint8_t *)o->state)[0x29]=1;
    }
}
void reclaimImage(Kind kind,void *shared,void *image) {
    // GPUSupport/context operations and GFX share operations carry opaque
    // GLD owners. Resolve registered identities, never Apple object layouts.
    Lock lock;reclaimImageLocked(kind,imageOwner(shared),lookup(image,kind));
}
bool candidateDescriptor(const void *descriptor,TegraGLDImage::Candidate &c) {
    if(!descriptor || !TegraGLDImage::decodeSurface(descriptor,TegraGLDImage::DescriptorBytes,c))return false;
    uint16_t type;memcpy(&type,descriptor,2);
    // Native IOSurface renderbuffer construction preserves bit2000 and kind2.
    // A bare kind2 is not evidence of a renderbuffer, nor may a renderbuffer
    // be sampled as GL_TEXTURE_2D just because it uses a GLD texture object.
    return (c.kind==3 && !(type&0x2000)) || (c.kind==2 && type==0x2802);
}
bool candidate(const Object *o,TegraGLDImage::Candidate &c) {
    if(!o || !o->descriptor)return false;
    if(candidateDescriptor(o->descriptor,c))return true;
    uint16_t type;memcpy(&type,o->descriptor,2);
    if((type&0x1c00)!=0x1000)return false;
    TegraGLDImage::CpuImage cpu;
    if(TegraGLDImage::decodeColorRenderbuffer(o->descriptor,TegraGLDImage::CpuDescriptorBytes,cpu)) {
        TegraGLDImage::Candidate pending={o->colorRenderbuffer?o->image.image.id:0,cpu.width,cpu.height,2};
        c=pending;return true;
    }
    if(!TegraGLDImage::decodeCpuLayout(o->descriptor,TegraGLDImage::CpuDescriptorBytes,cpu))return false;
    TegraGLDImage::Candidate pending={o->cpuImage?o->image.image.id:0,cpu.width,cpu.height,3};
    c=pending;return true;
}
static bool opaqueTexture(const Object *o) {
    TegraGLDImage::CpuImage image;
    return o && o->descriptor &&
        TegraGLDImage::decodeCpuLayout(o->descriptor,TegraGLDImage::CpuDescriptorBytes,image) &&
        image.type==0x1401 && image.format==0x1907;
}
bool resident(Object *parent,Object *o) {
    TegraGLDImage::Candidate c;
    if(o && !o->cpuImage && !o->colorRenderbuffer &&
       !TegraGLDImage::matchesSurface(o->descriptor,TegraGLDImage::DescriptorBytes,o->image.image.geometry))return false;
    if(o && o->colorRenderbuffer) {
        TegraGLDImage::CpuImage image;
        // RBO storage replacement invalidates pixels even at the same size.
        // Dirty callback flags alone do not replace the allocation.
        if(!o->state || !TegraGLDImage::decodeColorRenderbuffer(o->descriptor,TegraGLDImage::CpuDescriptorBytes,image) ||
           memcmp(&image,&o->cpuSnapshot,sizeof(image)))return false;
    }
    if(o && o->cpuImage) {
        TegraGLDImage::CpuImage cpu;
        if(!o->state || !TegraGLDImage::decodeCpuLayout(o->descriptor,TegraGLDImage::CpuDescriptorBytes,cpu))return false;
        if(o->gpuWritten) {
            if(cpu.width!=o->cpuSnapshot.width || cpu.height!=o->cpuSnapshot.height ||
               cpu.format!=o->cpuSnapshot.format || cpu.type!=o->cpuSnapshot.type)return false;
        }else if(o->cpuDirty || ((const uint8_t *)o->state)[0x10] || memcmp(&cpu,&o->cpuSnapshot,sizeof(cpu)))return false;
    }
    return parent && o && o->parent==parent && !parent->resourcesUncertain &&
        o->resource.resource && candidate(o,c) &&
        (o->resourceRoles&(c.kind==3?TegraRender::ImageTexture:TegraRender::ImageTarget))==
            (c.kind==3?TegraRender::ImageTexture:TegraRender::ImageTarget) && c.id==o->resource.surface &&
        c.width==o->resource.geometry.width && c.height==o->resource.geometry.height;
}
static bool gpuImageMatches(const TegraDisplay::Geometry &visible,const TegraDisplay::Geometry &gpu) {
    return TegraDisplay::surfaceLayout(visible) && TegraDisplay::geometry(gpu) && !(gpu.row&15) &&
        gpu.width==visible.width && gpu.height==visible.height && gpu.format==TegraDisplay::gpuBackingFormat(visible.format) &&
        gpu.elementBytes==TegraDisplay::colorElement(gpu.format);
}
bool retainedImage(const Object *o,const TegraGLDImage::Image &image,uint32_t roles) {
    return o->image.surface && o->resource.resource && o->resourceRoles==roles &&
        o->resource.surface==image.id && o->image.image.id==image.id && o->image.image.kind==image.kind &&
        !memcmp(&o->image.image.geometry,&image.geometry,sizeof(image.geometry)) &&
        gpuImageMatches(image.geometry,o->resource.geometry);
}
bool publishImage(Object *parent,Object *o,TegraGLDImage::Binding &pending,
                  const TegraGLDImage::Image &image,uint32_t roles) {
    if(flushNativeBatch()!=TegraRender::Success){TegraGLDImage::release(pending);return false;}
    if(!TegraDisplay::surfaceLayout(image.geometry)) {
        TegraGLDImage::release(pending);return false;
    }
    TegraRender::ImageResource resource=o->resource;
    if(!resource.resource || o->resourceRoles!=roles || resource.surface!=image.id ||
       memcmp(&o->image.image.geometry,&image.geometry,sizeof(image.geometry)) ||
       !gpuImageMatches(image.geometry,resource.geometry)) {
        TegraRender::ImportSurface request={TegraRender::Version,image.id,roles,0};
        uint32_t status=TegraGLDTransport::importSurface(parent->connection,request,&resource);
        if(status) {
            // Known provider admission rejections allocate no resource. A
            // transport error or malformed success may already have allocated
            // one: prevent blind retries until this shared endpoint closes.
            if(status!=TegraRender::BadArgument && status!=TegraRender::NoMemory &&
               status!=TegraRender::NotReady && status!=TegraRender::Busy)parent->resourcesUncertain=true;
            TegraGLDImage::release(pending);return false;
        }
        // Wrapped client rows/extent remain CPU-visible metadata. The kernel
        // imports a canonical shadow with independently validated GPU layout.
        if(!gpuImageMatches(image.geometry,resource.geometry)) {
            if(TegraGLDTransport::releaseImage(parent->connection,resource.resource))parent->resourcesUncertain=true;
            TegraGLDImage::release(pending);return false;
        }
        if(o->resource.resource && TegraGLDTransport::releaseImage(parent->connection,o->resource.resource)) {
            parent->resourcesUncertain=true;
            TegraGLDTransport::releaseImage(parent->connection,resource.resource);
            TegraGLDImage::release(pending);return false;
        }
    }
    TegraGLDImage::release(o->image);o->image=pending;o->resource=resource;o->resourceRoles=roles;
    memset(&pending,0,sizeof(pending));return true;
}
bool loadImage(Object *parent,Object *o,const void *descriptor,uint32_t roles) {
    if(!accepting() || !parent || !o || o->parent!=parent || parent->resourcesUncertain || !descriptor)return false;
    TegraGLDImage::Candidate c;
    if(!candidateDescriptor(descriptor,c) || ((roles&TegraRender::ImageTexture) && c.kind!=3))return false;
    // An owned IOSurface keeps its ID and immutable layout alive. Revalidate
    // the borrowed descriptor on every draw, but avoid a fresh Lookup/IsTiled
    // IPC and reference replacement for this same authorized backing. The
    // kernel still refreshes client pixels and acquires GPU leases per draw.
    if(o->image.image.id!=c.id || o->image.image.kind!=c.kind ||
       !TegraGLDImage::matchesSurface(descriptor,TegraGLDImage::DescriptorBytes,o->image.image.geometry) ||
       !retainedImage(o,o->image.image,roles)) {
        TegraGLDImage::Binding pending={};TegraGLDImage::Image image;
        if(!TegraGLDImage::prepare(descriptor,TegraGLDImage::DescriptorBytes,pending,image) ||
           !publishImage(parent,o,pending,image,roles))return false;
    }
    o->cpuImage=false;o->colorRenderbuffer=false;o->auxiliaryImage=false;o->gpuWritten=false;memset(&o->cpuSnapshot,0,sizeof(o->cpuSnapshot));return true;
}
bool loadAttachment(Object *parent,Object *o) {
    using namespace TegraRender;
    TegraGLDImage::Attachment image;
    if(!accepting() || !parent || !o || o->parent!=parent || !o->descriptor || !o->state ||
       parent->resourcesUncertain || !TegraGLDImage::decodeAttachment(o->descriptor,TegraGLDImage::CpuDescriptorBytes,image))return false;
    const uint32_t role=image.format==TegraAttachment::Depth16?ImageDepth:ImageStencil;
    if(o->auxiliaryImage && o->resource.resource && o->resourceRoles==role &&
       !memcmp(&image,&o->attachmentSnapshot,sizeof(image)) && !o->resource.surface &&
       TegraAttachment::geometry(o->resource.geometry)) {
        uint8_t *state=(uint8_t *)o->state;memset(state+4,0,12);state[0x10]=0;return true;
    }
    uint16_t storage;memcpy(&storage,(const uint8_t *)o->descriptor+TegraGLDImage::DescriptorBytes+10,2);
    if(storage!=0x2000)return false; // no replacement for GPU-current pixels
    if(flushNativeBatch()!=Success)return false;
    TegraAttachment::Allocate request={TegraAttachment::Version,image.format,image.width,image.height};
    ImageResource pending={};uint32_t result=TegraGLDTransport::allocateAttachment(parent->connection,request,&pending);
    if(result) {
        if(result!=BadArgument && result!=NoMemory && result!=NotReady && result!=Busy)parent->resourcesUncertain=true;
        return false;
    }
    if(o->resource.resource && TegraGLDTransport::releaseImage(parent->connection,o->resource.resource)) {
        parent->resourcesUncertain=true;TegraGLDTransport::releaseImage(parent->connection,pending.resource);return false;
    }
    TegraGLDImage::release(o->image);o->resource=pending;o->resourceRoles=role;o->attachmentSnapshot=image;
    o->auxiliaryImage=true;o->cpuImage=o->colorRenderbuffer=o->gpuWritten=false;
    uint8_t *state=(uint8_t *)o->state;memset(state+4,0,12);state[0x10]=0;return true;
}
bool loadTexture(Object *parent,Object *o) {
    TegraGLDImage::Attachment auxiliary;
    if(o && TegraGLDImage::decodeAttachment(o->descriptor,TegraGLDImage::CpuDescriptorBytes,auxiliary))
        return loadAttachment(parent,o);
    TegraGLDImage::Candidate c;
    if(!accepting() || !parent || !o || o->parent!=parent || parent->resourcesUncertain ||
       !o->state || !candidate(o,c))return false;
    if(o->mips && ((const uint8_t *)o->state)[0x10])o->mips->current=false;
    uint16_t type;memcpy(&type,o->descriptor,2);
    TegraGLDImage::CpuImage renderbuffer;
    if(TegraGLDImage::decodeColorRenderbuffer(o->descriptor,TegraGLDImage::CpuDescriptorBytes,renderbuffer)) {
        if(!resident(parent,o)) {
            TegraGLDImage::Binding pending={};TegraGLDImage::Image image;
            if(!TegraGLDImage::prepareColorRenderbuffer(o->descriptor,TegraGLDImage::CpuDescriptorBytes,pending,image) ||
               !publishImage(parent,o,pending,image,TegraRender::ImageTarget))return false;
            o->colorRenderbuffer=true;o->cpuImage=o->auxiliaryImage=o->gpuWritten=false;o->cpuSnapshot=renderbuffer;
        }
    }else if((type&0x1c00)==0x1000) {
        if(o->gpuWritten)return resident(parent,o); // CPU bitmap may be stale
        if(!resident(parent,o)) {
            TegraGLDImage::CpuImage cpu;
            TegraGLDImage::Binding pending={};TegraGLDImage::Image image;
            if(!TegraGLDImage::decodeCpuLayout(o->descriptor,TegraGLDImage::CpuDescriptorBytes,cpu))return false;
            bool renderable=TegraGLDImage::renderable(cpu);
            if(!(renderable?TegraGLDImage::prepareCpuTarget(o->descriptor,TegraGLDImage::CpuDescriptorBytes,pending,image):
                TegraGLDImage::prepareCpu(o->descriptor,TegraGLDImage::CpuDescriptorBytes,pending,image)) ||
               !publishImage(parent,o,pending,image,TegraRender::ImageTexture|(renderable?TegraRender::ImageTarget:0)))return false;
            o->cpuImage=true;o->colorRenderbuffer=o->auxiliaryImage=o->gpuWritten=false;o->cpuSnapshot=cpu;
        }
    } else if(!loadImage(parent,o,o->descriptor,c.kind==3?TegraRender::ImageTexture:TegraRender::ImageTarget))return false;
    // Track identities once, including later backing replacements. A texture
    // can leave CPU storage and return to it; the current flags/ID below
    // remain authoritative. Disposal removes the identity from this list.
    if(o->kind==TextureKind && (o->cpuImage || o->colorRenderbuffer) && !o->cpuTextureTracked) {
        o->cpuTextureNext=library.cpuTextures;library.cpuTextures=o;o->cpuTextureTracked=true;
    }
    uint8_t *state=(uint8_t *)o->state;
    memset(state+4,0,12);state[0x10]=0;o->cpuDirty=false;return true;
}
bool resolveFramebufferAttachments(Object *parent,const TegraGLDImage::Attachments &handles,
                                   const TegraGLDImage::Candidate &color,Object *&depth,Object *&stencil) {
    Object *objects[2]={};const uint32_t ids[2]={handles.depth,handles.stencil};
    for(unsigned i=0;i<2;++i)if(ids[i]) {
        objects[i]=lookupWire(ids[i],TextureKind);TegraGLDImage::Attachment attachment;
        if(!objects[i] || objects[i]->parent!=parent ||
           !TegraGLDImage::decodeAttachment(objects[i]->descriptor,TegraGLDImage::CpuDescriptorBytes,attachment) ||
           attachment.format!=(i?TegraAttachment::Stencil8:TegraAttachment::Depth16) ||
           attachment.width!=color.width || attachment.height!=color.height)return false;
    }
    depth=objects[0];stencil=objects[1];return true;
}
bool framebufferAttachments(Object *parent,Object *framebuffer,const TegraGLDImage::Candidate &color,
                            Object *&depth,Object *&stencil) {
    if(!parent || !framebuffer || framebuffer->parent!=parent)return false;
    TegraGLDImage::Attachments handles;
    return TegraGLDImage::decodeFramebuffer(framebuffer->descriptor,TegraGLDImage::FramebufferDescriptorBytes,
        framebuffer->state,TegraGLDImage::FramebufferStateBytes,handles) &&
        resolveFramebufferAttachments(parent,handles,color,depth,stencil);
}
Object *framebufferTexture(Object *parent,Object *o,TegraGLDImage::Candidate *geometry=0,
                           Object **depthOut=0,Object **stencilOut=0) {
    if(!parent || !o || o->parent!=parent || !o->descriptor || !o->state)return 0;
    TegraGLDImage::Attachments handles;
    if(!TegraGLDImage::decodeFramebuffer(o->descriptor,TegraGLDImage::FramebufferDescriptorBytes,
                                       o->state,TegraGLDImage::FramebufferStateBytes,handles))return 0;
    Object *texture=lookupWire(handles.color,TextureKind);
    TegraGLDImage::Candidate c;uint16_t kind;memcpy(&kind,o->descriptor,2);
    if(!texture || texture->parent!=parent || !candidate(texture,c) || kind!=(c.kind==3?3:0x2000))return 0;
    uint16_t storage;memcpy(&storage,texture->descriptor,2);
    if((storage&0x1c00)==0x1000) {
        TegraGLDImage::CpuImage cpu;
        if(c.kind==2) {
            if(!TegraGLDImage::decodeColorRenderbuffer(texture->descriptor,TegraGLDImage::CpuDescriptorBytes,cpu))return 0;
        }else if(!TegraGLDImage::decodeCpuLayout(texture->descriptor,TegraGLDImage::CpuDescriptorBytes,cpu) ||
                 !TegraGLDImage::renderable(cpu))return 0;
    }
    Object *depth=0,*stencil=0;
    if(!resolveFramebufferAttachments(parent,handles,c,depth,stencil))return 0;
    if(geometry)*geometry=c;if(depthOut)*depthOut=depth;if(stencilOut)*stencilOut=stencil;
    return texture;
}
// The caller validated these associations under the same registry lock.
// Imports may replace backing generations, but never edit native GL state.
bool loadFramebufferResolved(Object *parent,Object *o,Object *texture,Object *depth,Object *stencil) {
    if(!parent || !o || o->parent!=parent || !o->state)return false;
    uint8_t *state=(uint8_t *)o->state;state[0x29]=1;
    if(!accepting())return false;
    if(!texture || !loadTexture(parent,texture))return false;
    if((depth && !loadAttachment(parent,depth)) || (stencil && !loadAttachment(parent,stencil)))return false;
    if(texture->cpuImage || texture->colorRenderbuffer) {
        // A changed CPU upload owns a new IOSurface generation. Keep the
        // FBO's independent reference while that generation stays current.
        if(!retainedImage(o,texture->image.image,TegraRender::ImageTarget)) {
            TegraGLDImage::Binding pending={};
            if(!TegraGLDImage::retain(texture->image,pending) ||
               !publishImage(parent,o,pending,pending.image,TegraRender::ImageTarget))return false;
        }
    }else if(!loadImage(parent,o,texture->descriptor,TegraRender::ImageTarget))return false;
    state[0x28]=state[0x29]=0;return true;
}
bool loadFramebuffer(Object *parent,Object *o) {
    if(!parent || !o || o->parent!=parent || !o->state)return false;
    ((uint8_t *)o->state)[0x29]=1;
    if(!accepting())return false;
    Object *depth=0,*stencil=0,*texture=framebufferTexture(parent,o,0,&depth,&stencil);
    return texture && loadFramebufferResolved(parent,o,texture,depth,stencil);
}
void markFramebufferResolved(Object *parent,Object *framebuffer,Object *depth,Object *stencil) {
    if(!parent || !framebuffer || !framebuffer->resource.surface)return;
    for(Object *texture=library.cpuTextures;texture;texture=texture->cpuTextureNext)
        if(texture->parent==parent && (texture->cpuImage || texture->colorRenderbuffer) &&
           texture->image.image.id==framebuffer->resource.surface)texture->gpuWritten=true;
    if(depth)depth->gpuWritten=true;if(stencil)stencil->gpuWritten=true;
}
void markFramebufferWritten(Object *parent,Object *framebuffer) {
    Object *depth=0,*stencil=0;framebufferTexture(parent,framebuffer,0,&depth,&stencil);
    markFramebufferResolved(parent,framebuffer,depth,stencil);
}
int prepareFramebuffer(Object *parent,Object *o,TegraGLDImage::Image &output,
                       const TegraGLDImage::Runtime *runtime) {
    if(!parent || !o || o->parent!=parent)return BadValue;
    if(!o->descriptor || !o->state)return BadAddress;
    uint32_t handle;
    if(!TegraGLDImage::decodeFramebuffer(o->descriptor,TegraGLDImage::FramebufferDescriptorBytes,
                                       o->state,TegraGLDImage::FramebufferStateBytes,handle))return BadValue;
    Object *texture=lookupWire(handle,TextureKind);
    if(!texture || texture->parent!=parent)return BadValue;
    if(framebufferTexture(parent,o)!=texture)return BadValue;
    if(!texture->descriptor)return BadAddress;
    TegraGLDImage::Candidate candidate;
    uint16_t kind;memcpy(&kind,o->descriptor,2);
    TegraGLDImage::CpuImage cpu;
    if(kind==0x2000 && TegraGLDImage::decodeColorRenderbuffer(texture->descriptor,TegraGLDImage::CpuDescriptorBytes,cpu)) {
        if(texture->colorRenderbuffer && resident(parent,texture)) {
            if(!TegraGLDImage::retain(texture->image,o->image))return BadValue;
            output=o->image.image;return Success;
        }
        return TegraGLDImage::prepareColorRenderbuffer(texture->descriptor,TegraGLDImage::CpuDescriptorBytes,o->image,output)?Success:BadValue;
    }
    if(kind==3 && TegraGLDImage::decodeCpuLayout(texture->descriptor,TegraGLDImage::CpuDescriptorBytes,cpu) &&
       TegraGLDImage::renderable(cpu)) {
        if(texture->cpuImage && texture->gpuWritten) {
            if(!TegraGLDImage::retain(texture->image,o->image))return BadValue;
            output=o->image.image;return Success;
        }
        return TegraGLDImage::prepareCpuTarget(texture->descriptor,TegraGLDImage::CpuDescriptorBytes,o->image,output)?Success:BadValue;
    }
    if(!candidateDescriptor(texture->descriptor,candidate) || kind!=(candidate.kind==3?3:0x2000))return BadValue;
    return TegraGLDImage::prepare(texture->descriptor,TegraGLDImage::DescriptorBytes,o->image,output,runtime)?Success:BadValue;
}
int compile(Object *o,TegraGLDShader::Program &output,const TegraGLDShader::Runtime *runtime,bool activeOnly=false) {
    if(!o->descriptor)return BadAddress;
    TegraGLDShader::Descriptor descriptor;memcpy(&descriptor,o->descriptor,sizeof(descriptor));
    size_t bytes=0;
    TegraGLDShader::Status status=TegraGLDShader::sourceSize(descriptor,bytes);
    const bool matchingRuntime=runtime?!o->compiledNativeRuntime &&
        runtime->linearize==o->compiledRuntime.linearize && runtime->release==o->compiledRuntime.release:
        o->compiledNativeRuntime;
    if(status==TegraGLDShader::Compiled && o->compiledSource && matchingRuntime &&
       bytes==o->compiledSourceBytes && !memcmp(&descriptor,&o->compiledDescriptor,sizeof(descriptor)) &&
       tegraBytesEqual(descriptor.rawPP,o->compiledSource,bytes)) {
        if(o->compiledResult!=Success)return o->compiledResult;
        if(activeOnly)return TegraGLDShader::copyActiveProgram(*o->compiledStage,output)?Success:BadValue;
        output=*o->compiledStage;return Success;
    }
    // Own an exact source snapshot, not a hash or a borrowed PP identity.
    // Cache allocation is optional and bounded; exhaustion never changes the
    // native compile result. Uniform values are rebound on every submission.
    void *snapshot=status==TegraGLDShader::Compiled && bytes<=0x10000?malloc(bytes):0;
    if(snapshot)memcpy(snapshot,descriptor.rawPP,bytes);
    if(status==TegraGLDShader::Compiled)status=runtime?TegraGLDShader::compile(descriptor,*runtime,output):
        TegraGLDShader::compileNative(descriptor,output);
    int result;
    switch(status) {
    case TegraGLDShader::Compiled:result=Success;break;
    case TegraGLDShader::NoMemory:
    case TegraGLDShader::ResourceLimit:result=BadAlloc;break;
    case TegraGLDShader::InvalidDescriptor:
    case TegraGLDShader::InvalidPP:result=BadValue;break;
    default:result=BadCodeModule;break;
    }
    if(status==TegraGLDShader::Compiled || status==TegraGLDShader::UnsupportedPP || status==TegraGLDShader::ResourceLimit) {
        // A native linearizer may change its input. Cache only a proven stable
        // envelope. Future raw edits or descriptor/runtime changes miss even
        // when GLE reuses the same pointer; modification also invalidates it.
        // Backend rejections are deterministic. Linearizer allocation failures
        // still retry because the same shader can succeed when memory returns.
        size_t after=0;
        if(snapshot && TegraGLDShader::sourceSize(descriptor,after)==TegraGLDShader::Compiled && after==bytes &&
           tegraBytesEqual(snapshot,descriptor.rawPP,bytes)) {
            TegraGLDShader::Program *stage=result==Success?
                (TegraGLDShader::Program *)malloc(sizeof(*stage)):0;
            if(stage || result!=Success) {
                if(stage)*stage=output;
                invalidateStage(o);o->compiledStage=stage;o->compiledSource=snapshot;o->compiledResult=result;
                o->compiledSourceBytes=bytes;o->compiledDescriptor=descriptor;
                o->compiledNativeRuntime=!runtime;
                if(runtime)o->compiledRuntime=*runtime;
                snapshot=0;
            }
        }
    }
    free(snapshot);
    if(result!=Success)traceFailure("shader compile",status,descriptor.type,descriptor.stage,(uint32_t)bytes);
    return result;
}
struct OwnedProgramFrame {
    TegraRender::ProgramFrame *frame;
    OwnedProgramFrame():frame(library.frameScratch.take(true)){}
    ~OwnedProgramFrame(){if(accepting())library.frameScratch.put(frame);else free(frame);}
private:
    OwnedProgramFrame(const OwnedProgramFrame &);
    OwnedProgramFrame &operator=(const OwnedProgramFrame &);
};
uint32_t wireWord(const void *p,size_t offset) {
    uint32_t word;memcpy(&word,(const uint8_t *)p+offset,4);return word;
}
uint16_t wireHalf(const void *p,size_t offset) {
    uint16_t half;memcpy(&half,(const uint8_t *)p+offset,2);return half;
}
static bool samplerWrap(uint16_t mode,uint32_t &output) {
    switch(mode) {
    case 0x812f:output=TegraRender::ClampToEdge;return true;
    case 0x2901:output=TegraRender::Repeat;return true;
    case 0x8370:output=TegraRender::MirroredRepeat;return true;
    default:return false;
    }
}
Object *currentTexture(Object *context,unsigned unit,bool &linear,uint32_t *wrap=0,bool *magLinear=0,
                       uint32_t *mip=0) {
    if(unit>=16)return 0;
    uint32_t address=wireWord(context->common,0x470c+unit*0x2c);
    if(!address || (address&3) || address>0xffffffffU-0x420U) {
        traceFailure("texture native address",TegraRender::BadArgument,unit,address);return 0;
    }
    // Match the borrowed engine record against registered descriptor/state
    // pairs before dereferencing it. Native GL pointers are not GLD handles.
    Object::TextureBinding &binding=context->textureBindings[unit];
    // A cached pointer is never dereferenced until the live handle registry
    // has established its kind/lifetime again. Reused allocations must also
    // match this share and the current native descriptor/state pair.
    Object *texture=binding.address==address?lookup(binding.texture,TextureKind):0;
    Object *sampler=binding.address==address?lookup(binding.sampler,SamplerKind):0;
    if(!texture || !sampler || texture->parent!=context->parent || sampler->parent!=context->parent ||
       texture->descriptor!=(const void *)(uintptr_t)(address+0x370) ||
       texture->state!=(void *)(uintptr_t)(address+0x38) ||
       sampler->descriptor!=(const void *)(uintptr_t)(address+0x3f0) ||
       sampler->state!=(void *)(uintptr_t)(address+0xf8)) {
        texture=lookupDescriptor(context->parent,TextureKind,(const void *)(uintptr_t)(address+0x370),
            (void *)(uintptr_t)(address+0x38));
        sampler=lookupDescriptor(context->parent,SamplerKind,(const void *)(uintptr_t)(address+0x3f0),
            (void *)(uintptr_t)(address+0xf8));
    }
    const void *native=(const void *)(uintptr_t)address;
    if(!texture || !sampler) {
        traceFailure("texture native records",TegraRender::BadArgument,unit,address,!!texture,!!sampler);return 0;
    }
    if(lookupWire(wireWord(native,0x18),TextureKind)!=texture ||
       lookupWire(wireWord(native,0xd8),SamplerKind)!=sampler) {
        traceFailure("texture native handles",TegraRender::BadArgument,unit,address,wireWord(native,0x18),wireWord(native,0xd8));return 0;
    }
    binding.texture=texture;binding.sampler=sampler;binding.address=address;
    // Native GLE sampler descriptor stores MIN_FILTER before MAG_FILTER.
    const void *s=sampler->descriptor;uint16_t filter=wireHalf(s,0),mag=wireHalf(s,2);
    if(filter>=0x2700 && filter<=0x2703) {
        TegraGLDImage::Candidate image;
        // A complete 1x1 texture has only level zero. Other mip filters
        // require an independently validated chain of native CPU pixels.
        if(!candidate(texture,image) || image.kind!=3) {
            traceFailure("texture mip filter",TegraRender::BadArgument,unit,filter,wireWord(texture->descriptor,0xb0),wireWord(texture->descriptor,0xd4));return 0;
        }
        if(image.width!=1 || image.height!=1) {
            if(!mip || !TegraGLDImage::mipDescriptorBytes(texture->descriptor,TegraGLDImage::DescriptorBytes)) {
                traceFailure("texture mip filter",TegraRender::BadArgument,unit,filter,
                    wireWord(texture->descriptor,0xb0),wireWord(texture->descriptor,0xd4));return 0;
            }
            *mip=1U|(filter&2U);
        }
        filter=(filter&1U)?0x2601:0x2600;
    }
    uint32_t wrapS=0,wrapT=0;
    if((filter!=0x2600 && filter!=0x2601) || (mag!=0x2600 && mag!=0x2601) ||
       wireHalf(s,4)!=0x203 || wireHalf(s,6) || !samplerWrap(wireHalf(s,8),wrapS) || !samplerWrap(wireHalf(s,10),wrapT) ||
       // gfxInitializeGLSamplerState (10B329,325da140) ORs only bit0
       // into byte14. The other bits and byte15 retain old storage; real CA
       // samplers carry e7/ff here. They are not part of this sampler contract.
       (wireHalf(s,12)!=0x2901 && wireHalf(s,12)!=0x812f) || !(((const uint8_t *)s)[14]&1U) ||
       wireWord(s,16)!=0x3f800000 || wireWord(s,20)!=0xc47a0000 || wireWord(s,24)!=0x447a0000 ||
       wireWord(s,28) || wireWord(s,32) || wireWord(s,36) || wireWord(s,40) || wireWord(s,44)) {
        traceFailure("texture sampler state",TegraRender::BadArgument,wireWord(s,0),wireWord(s,4),wireWord(s,8),wireWord(s,12));
        traceFailure("texture sampler LOD",TegraRender::BadArgument,wireWord(s,16),wireWord(s,20),wireWord(s,24),wireWord(s,28));
        traceFailure("texture sampler tail",TegraRender::BadArgument,wireWord(s,32),wireWord(s,36),wireWord(s,40),wireWord(s,44));return 0;
    }
    // Callers which do not serialize wrap state must retain clamp semantics.
    if(!wrap && (wrapS || wrapT))return 0;
    if(!magLinear && mag!=filter)return 0;
    if(wrap){wrap[0]=wrapS;wrap[1]=wrapT;}
    if(magLinear)*magLinear=mag==0x2601;
    linear=filter==0x2601;return texture;
}
bool currentProgram(Object *context,ProgramQuad &q) {
    // Current 10B329 ARMv7, one renderer. Use only registered GLD handles
    // before following the framework's borrowed native program state.
    Object *program=lookupWire(wireWord(context->privateState,0x164),ProgramKind);
    if(!program || program->parent!=context->parent ||
       lookupWire(wireWord(context->privateState,0x174),ProgramKind)!=program)return false;
    uint32_t address=wireWord(context->common,0x5804);
    if(!address || (address&3) || address>0xffffffffU-0x5d88U ||
       program->words[0]!=address+0x5bc4U || program->words[1]!=address+0x5d60U)return false;
    const void *native=(const void *)(uintptr_t)address;
    if(wireWord(native,0x10)!=10 || !((const uint8_t *)native)[0x5d4a] ||
       wireWord(native,0x5bc4)!=0x11 || wireWord(native,0x5bd8) || wireWord(native,0x5be8))return false;
    Object *vp=lookupWire(wireWord(native,0x5d60),PipelineKind),
           *fp=lookupWire(wireWord(native,0x5d70),PipelineKind);
    if(!vp || !fp || vp->parent!=context->parent || fp->parent!=context->parent ||
       vp->descriptor!=(const uint8_t *)native+0x364 || fp->descriptor!=(const uint8_t *)native+0x4c84 ||
       vp->state!=(const uint8_t *)native+0x3a8 || fp->state!=(const uint8_t *)native+0x4cc8)return false;
    uint32_t vectors=wireWord(native,0x5be4),storage=wireWord(native,0x5be0);
    if(vectors>1024 || (vectors && (!storage || storage>0xffffffffU-vectors*16)))return false;
    q.vertexPipeline=vp;q.fragmentPipeline=fp;
    q.vertexVectors=q.fragmentVectors=(const void *)(uintptr_t)storage;
    q.vertexBytes=q.fragmentBytes=vectors*16;return true;
}
}
static int waitShareLocked(Object *shared,Lock &lock);
static bool restoreUploadLocked(Object *parent,Object *texture,Lock &lock) {
    if(!parent || !texture || texture->parent!=parent || !texture->cpuImage ||
       !texture->image.surface || !texture->descriptor || !texture->state || parent->resourcesUncertain)return false;
    uint32_t sourceID=texture->image.image.id;
    bool rendered=texture->gpuWritten;
    uint32_t generation=texture->cpuSnapshot.generation;
    if(rendered) {
        if(parent->children==~0U || texture->children==~0U)return false;
        ++parent->children;++texture->children;
        int result=waitShareLocked(parent,lock);
        --texture->children;--parent->children;
        if(result || !accepting() || parent->resourcesUncertain || texture->image.image.id!=sourceID)return false;
    }
    // Re-read after completion I/O: GLE may have allocated/replaced the CPU
    // destination while another context was being drained.
    TegraGLDImage::CpuImage destination;
    if(!TegraGLDImage::decodeCpuDestination(texture->descriptor,TegraGLDImage::CpuDescriptorBytes,destination) ||
       destination.width!=texture->cpuSnapshot.width || destination.height!=texture->cpuSnapshot.height ||
       destination.format!=texture->cpuSnapshot.format || destination.type!=texture->cpuSnapshot.type ||
       (rendered && destination.generation!=generation) ||
       !TegraGLDImage::restoreCpu(destination,texture->image))return false;
    texture->cpuSnapshot=destination;texture->gpuWritten=false;return true;
}
int createTexture(void *shared,void **output,const void *descriptor,void *state) {
    return createImage(TextureKind,shared,output,descriptor,state);
}
int destroyTexture(void *shared,void *texture) {return destroyImage(TextureKind,shared,texture);}
void reclaimTexture(void *shared,void *texture) {reclaimImage(TextureKind,shared,texture);}
int restoreTexture(void *shared,void *texture,uint32_t face,uint32_t level) {
    Lock lock;Object *parent=imageOwner(shared),*o=lookup(texture,TextureKind);
    if(!accepting() || !parent || !o || o->parent!=parent || parent->resourcesUncertain ||
       face || level || !o->cpuImage || !o->image.surface || !o->descriptor || !o->state)return 0;
    // BOOL success requires copied pixels; GPU-written backings must first
    // reach real completion and kernel target cache synchronization.
    return restoreUploadLocked(parent,o,lock)?1:0;
}
int textureLevelInfo(void *owner,void *texture,uint32_t face,uint32_t level,
                     uint32_t selector,int32_t *value) {
    Lock lock;Object *parent=imageOwner(owner),*o=lookup(texture,TextureKind);
    if(!accepting())return BadCodeModule;
    if(!parent || !o || o->parent!=parent)return BadValue;
    if(!value || !o->descriptor)return BadAddress;
    if(face || level)return BadOperation;
    TegraGLDImage::LevelInfo info;
    uint16_t storage;memcpy(&storage,o->descriptor,2);
    size_t bytes=(storage&0x1c00)==0x1000?TegraGLDImage::CpuDescriptorBytes:TegraGLDImage::DescriptorBytes;
    if(!TegraGLDImage::levelInfo(o->descriptor,bytes,info))return BadOperation;
    int32_t result;
    // Mercury's actual gpumGetTextureLevelInfo maps these selectors from
    // its private format record. Produce GL metadata directly, never that
    // SGX record or its storage-size/vendor encoding.
    switch(selector) {
    case 0x1000:result=(int32_t)info.width;break;
    case 0x1001:result=(int32_t)info.height;break;
    case 0x8071:result=1;break;
    case 0x1003:result=(int32_t)info.internalFormat;break;
    case 0x805c:result=(int32_t)info.red;break;
    case 0x805d:result=(int32_t)info.green;break;
    case 0x805e:result=(int32_t)info.blue;break;
    case 0x805f:result=(int32_t)info.alpha;break;
    case 0x8060:result=(int32_t)info.luminance;break;
    case 0x8061:result=(int32_t)info.intensity;break;
    case 0x884a:result=(int32_t)info.depth;break;
    case 0x88f1:result=(int32_t)info.stencil;break;
    case 0x8c3f: // shared component sizes
    case 0x86a0:case 0x86a1: // compressed byte count / compressed flag
    case 0x8cab:case 0x9106:result=0;break; // no multisampling
    case 0x9107:result=1;break; // fixed sample locations
    default:return BadOperation;
    }
    *value=result;return Success;
}
static void unbindObject(void *context,void *object,Kind kind) {
    Lock lock(true);Object *o=lookup(context,ContextKind),*binding=lookup(object,kind);
    if(!o)return;
    if(!object && kind==VertexArrayKind) {
        // The native VA unbind also permits an empty current binding.
        if((!accepting() || !o->parent || !o->connection || o->finishing ||
            o->quadUncertain || o->parent->resourcesUncertain) && !o->driverError)o->driverError=0x502;
        return;
    }
    if(!accepting() || !o->parent || !o->connection || !binding ||
       binding->parent!=o->parent || o->finishing || o->quadUncertain ||
       o->parent->resourcesUncertain) {
        if(!o->driverError)o->driverError=0x502;
    }
    // GLE owns its current binding pointers. No cached GPU state needs to be
    // invalidated here: accepted frames copied their stages/bindings and the
    // kernel holds independent image leases. Destruction releases this
    // object's ownership separately; unbind never waits, retires or imports.
}
int bufferSubData(void *context,void *buffer,int32_t offset,int32_t size,const void *data) {
    Lock lock(true);Object *o=lookup(context,ContextKind),*binding=lookup(buffer,BufferKind);
    // Original glBufferSubData_Exec tests this as a boolean, not a CGL status:
    // nonzero suppresses GLE's memcpy and claims ownership of updated storage.
    // CPU staging has no GPU buffer allocation. Leave descriptor, dirty flags
    // and caller data to the original GLE fallback, including while work waits.
    if(o && (!accepting() || !o->parent || !o->connection || !binding ||
       binding->parent!=o->parent || offset<0 || size<0 ||
       offset>0x7fffffff-size || (size && !data) || o->finishing ||
       o->quadUncertain || o->parent->resourcesUncertain)) {
        if(!o->driverError)o->driverError=0x502;
    }
    return 0;
}
static bool bufferFallbackOwner(void *owner,Object *buffer,Object *other=0) {
    Object *context=lookup(owner,ContextKind),*shared=imageOwner(owner);
    bool valid=accepting() && shared && shared->connection && buffer &&
        buffer->parent==shared && (!other || other->parent==shared) && !shared->resourcesUncertain &&
        (!context || (!context->finishing && !context->quadUncertain));
    if(!valid && context && !context->driverError)context->driverError=0x502;
    return valid;
}
static bool bufferRange(Object *buffer,uint32_t address,uint32_t bytes) {
    if(!buffer || buffer->kind!=BufferKind || !buffer->descriptor || !bytes)return false;
    // gfxCreatePluginBuffer receives GLE buffer+18, then passes descriptor
    // +20 to GLD: descriptor starts at native buffer+38. BufferData stores
    // CPU pointer/length at native+38/+40 and its current flag at+4b.
    // No GPU buffer backing is represented by these objects.
    const uint8_t *d=(const uint8_t *)buffer->descriptor;
    uint32_t base=0,length=0,writer=0;
    memcpy(&base,d,4);memcpy(&length,d+8,4);memcpy(&writer,d+0x30,4);
    if(!base || !length || length>0x7fffffffU || d[0x13]!=1 || d[0x44] || writer ||
       base>0xffffffffU-length || address<base || address-base>length || bytes>length-(address-base))return false;
    return true;
}
int loadBuffer(void *owner,void *buffer) {
    Lock lock(true);
    if(!bufferFallbackOwner(owner,lookup(buffer,BufferKind)))return 0;
    // No GPU buffer allocation is represented by this identity. Do not clear
    // GLE's dirty word or return a nonzero error as a successful boolean load.
    // The generic IMM/TCL producer still reads the original CPU buffer.
    return 0;
}
int copyBufferSubData(void *owner,void *source,void *destination) {
    Lock lock(true);Object *input=lookup(source,BufferKind),*output=lookup(destination,BufferKind);
    if(!output) {
        Object *context=lookup(owner,ContextKind);
        if(context && !context->driverError)context->driverError=0x502;
        return 0;
    }
    if(!bufferFallbackOwner(owner,input,output))return 0;
    // GLE validates offsets/size and performs the CPU copy. The driver must
    // neither consume borrowed storage nor acknowledge an unperformed copy.
    return 0;
}
void restoreBufferData(void *owner,void *buffer) {
    Lock lock(true);
    if(!bufferFallbackOwner(owner,lookup(buffer,BufferKind)))return;
    // Every supported buffer retains its original GLE CPU allocation. The
    // native restore notification has no status result and requires no GPU
    // readback for this storage model. Accepted draws own independent bytes.
}
void unbindBuffer(void *context,void *buffer) {unbindObject(context,buffer,BufferKind);}
void unbindTexture(void *context,void *texture) {unbindObject(context,texture,TextureKind);}
void unbindPipeline(void *context,void *pipeline) {unbindObject(context,pipeline,PipelineKind);}
void unbindFramebuffer(void *context,void *framebuffer) {unbindObject(context,framebuffer,FramebufferKind);}
void unbindVertexArray(void *context,void *array) {unbindObject(context,array,VertexArrayKind);}
int setInteger(void *context,uint32_t selector,const int32_t *values) {
    Lock lock;
    if(!values)return BadAddress;
    if(!accepting())return BadCodeModule;
    Object *o=lookup(context,ContextKind);
    if(!o || !o->parent || !o->connection)return BadValue;
    if(selector==0x2c1) {
        // Actual EAGL sendNotification:forTransaction:onLayer: forwards
        // identity, transaction/token and layer through GLI. Kernel routing
        // distinguishes framebuffer Swap gates from scaler conditions.
        uint32_t words[3];memcpy(words,values,sizeof(words));
        TegraRender::GraphicsNotification request={TegraRender::Version,words[0],words[1],words[2]};
        if(!TegraRender::validate(request) || o->quadUncertain || o->parent->resourcesUncertain) {
            traceFailure("notification validation",TegraRender::BadArgument,words[0],words[1],words[2]);
            return BadOperation;
        }
        TegraGLDTransport::Session session={o->parent->connection,o->connection,0};
        uint32_t result=TegraGLDTransport::signalGraphicsNotification(&session,request);
        static unsigned traced;
        if(traced++<8)fprintf(stderr,"[tegra-gld] notification identity=%x transaction=%u layer=%u result=%x\n",words[0],words[1],words[2],result);
        return result==TegraRender::Success?Success:BadOperation;
    }
    // Current Mercury forwards399 to device+f0; the SGX default branch
    // returns zero without reading its payload or mutating any state. GLI
    // already owns the view/RBO metadata. This does not flush or present.
    return selector==0x399?Success:BadOperation;
}
int getInteger(void *context,uint32_t selector,int32_t *values) {
    Lock lock(true);
    if(!values)return BadAddress;
    if(!accepting())return BadCodeModule;
    Object *o=lookup(context,ContextKind);
    if(!o || !o->parent || !o->connection)return BadValue;
    if(selector!=0x25c)return BadOperation;
    // CA tests these two capability bits before selecting view transforms
    // and tiled allocation. BGRA option10 is independent and is preserved
    // by the original CA callback. Do not advertise SGX's tiled capability.
    values[0]=0;return Success;
}
int modifyTexture(void *shared,void *texture,uint32_t flags) {
    Lock lock;Object *parent=lookup(shared,SharedKind),*o=lookup(texture,TextureKind);
    if(!accepting())return BadCodeModule;
    if(!parent || !o || o->parent!=parent)return BadValue;
    if(!o->state)return BadAddress;
    // The original Mercury entry ignores the third word and sets image
    // state +0x10 mask0x2. GFXShared separately records geometry/level flags.
    // This acknowledges metadata dirtiness, not storage or pixel uploads.
    // Our IOSurface load/draw paths revalidate the current descriptor and
    // backing before use. Keep the previous owned resource until replacement
    // is validated; pending kernel jobs retain their independent leases.
    (void)flags;
    if(o->mips)o->mips->current=false;
    // GLE geometry changes increment level+0; GPU data dirtiness does not.
    // CPU destination allocation can change address/row without replacing
    // pixels, so it must preserve GPU authority until the restore callback.
    if(o->gpuWritten) {
        if(o->auxiliaryImage) {
            TegraGLDImage::Attachment image;
            if(TegraGLDImage::decodeAttachment(o->descriptor,TegraGLDImage::CpuDescriptorBytes,image) &&
               memcmp(&image,&o->attachmentSnapshot,sizeof(image)))o->gpuWritten=false;
        }
        TegraGLDImage::CpuImage cpu;
        bool decoded=o->colorRenderbuffer?
            TegraGLDImage::decodeColorRenderbuffer(o->descriptor,TegraGLDImage::CpuDescriptorBytes,cpu):
            TegraGLDImage::decodeCpuLayout(o->descriptor,TegraGLDImage::CpuDescriptorBytes,cpu);
        if(decoded &&
           (cpu.width!=o->cpuSnapshot.width || cpu.height!=o->cpuSnapshot.height ||
           cpu.format!=o->cpuSnapshot.format || cpu.type!=o->cpuSnapshot.type ||
           cpu.generation!=o->cpuSnapshot.generation))o->gpuWritten=false;
    }
    ((uint8_t *)o->state)[0x10]|=2;return Success;
}
int loadTexture(void *shared,void *texture) {
    Lock lock(true);Object *o=lookup(texture,TextureKind);
    int result=loadTexture(lookup(shared,SharedKind),o)?1:0;
    if(!result && o && o->descriptor)
        traceFailure("texture load",1,wireHalf(o->descriptor,0),wireWord(o->descriptor,0xb0),
            wireWord(o->descriptor,0xb8),wireWord(o->descriptor,0xd4));
    return result;
}
int modifyTextureSubImage(void *context,void *texture,uint32_t level,uint32_t face,
    int32_t x,int32_t y,int32_t z,int32_t width,int32_t height,int32_t depth) {
    Lock lock;Object *caller=lookup(context,ContextKind),*o=lookup(texture,TextureKind);
    // This callback returns a boolean, not a CGL error. Any nonzero value
    // tells GLE the upload completed and permits it to discard CPU storage.
    if(!accepting() || !caller || !o || o->parent!=caller->parent ||
       !o->descriptor || !o->state)return 0;
    uint16_t type;memcpy(&type,o->descriptor,2);
    if((type&0x1c00)!=0x1000)return 0;
    TegraGLDImage::CpuImage cpu;
    if(face || z || depth!=1 || x<0 || y<0 || width<=0 || height<=0)return 0;
    if(level) {
        // These levels are always kept in GLE's CPU storage. Its fallback
        // updates them in place without changing the native geometry counter.
        TegraGLDImage::CpuMipChain chain;
        const size_t bytes=TegraGLDImage::mipDescriptorBytes(o->descriptor,TegraGLDImage::DescriptorBytes);
        if(!bytes || !TegraGLDImage::decodeMipChain(o->descriptor,bytes,chain) || level>=chain.count)return 0;
        cpu=chain.levels[level];
    }else if(!TegraGLDImage::decodeCpuLayout(o->descriptor,TegraGLDImage::CpuDescriptorBytes,cpu))return 0;
    if((uint32_t)x>cpu.width || (uint32_t)y>cpu.height ||
       (uint32_t)width>cpu.width-(uint32_t)x || (uint32_t)height>cpu.height-(uint32_t)y)return 0;
    if(o->mips)o->mips->current=false;
    if(!level && o->gpuWritten) {
        bool complete=x==0 && y==0 && (uint32_t)width==cpu.width && (uint32_t)height==cpu.height;
        if(!complete) {
            TegraGLDImage::CpuImage destination;
            if(!TegraGLDImage::decodeCpuDestination(o->descriptor,TegraGLDImage::CpuDescriptorBytes,destination)) {
                // The original BOOL0 path sees level+0xb bit40, allocates
                // storage and calls restore-data before ImagePut. Preserve
                // GPU authority for that callback; absence of a CPU bitmap
                // at this boundary is normal, not GL_INVALID_OPERATION.
                ((uint8_t *)o->state)[0x10]|=2;return 0;
            }
            if(caller->children==~0U) {if(!caller->driverError)caller->driverError=0x502;return 0;}
            // restoreUploadLocked drops the registry mutex during finish;
            // keep this context alive as well as the texture/shared owner.
            ++caller->children;
            bool restored=restoreUploadLocked(caller->parent,o,lock);
            --caller->children;
            if(!restored) {
                if(!caller->driverError)caller->driverError=0x502;
                return 0;
            }
        }
        // A full overwrite can defer readback to the original GLE fallback.
        // Keep GPU authority until its finish/restore boundary has drained
        // accepted writes; clearing it here could bypass the real fence.
    }
    // Zero continues to native ImagePut; the following load imports a new
    // backing with the completed GLE bitmap. Keep the old owned surface for
    // accepted work, but invalidate its residency before CPU pixels change.
    ((uint8_t *)o->state)[0x10]|=2;return 0;
}
int generateTextureMipmaps(void *context,void *texture,uint32_t face,uint32_t flags) {
    Lock lock;Object *caller=lookup(context,ContextKind),*o=lookup(texture,TextureKind);
    if(!accepting() || !caller || !o || o->parent!=caller->parent ||
       !o->descriptor || !o->state || face || flags)return 0;
    if(o->mips)o->mips->current=false;
    TegraGLDImage::Candidate image;
    if(!caller->finishing && !caller->quadUncertain && !caller->parent->resourcesUncertain &&
       candidate(o,image) && image.kind==3 && image.width==1 && image.height==1 &&
       loadTexture(caller->parent,o)) {
        // For a 1x1 base, q=0 and there are no derived mip levels to write.
        // Retain a real backing for later native restore/residency callbacks;
        // no GPU submission, fence completion or base authority change occurs.
        return 1;
    }
    if(o->cpuImage && o->gpuWritten) {
        TegraGLDImage::CpuImage destination;
        // GLE may need to allocate the CPU base first. In that case its
        // native restore callback will request the pixels after allocation.
        if(TegraGLDImage::decodeCpuDestination(o->descriptor,TegraGLDImage::CpuDescriptorBytes,destination)) {
            if(caller->children==~0U)return 0;
            ++caller->children;
            const bool restored=restoreUploadLocked(caller->parent,o,lock);
            --caller->children;
            if(!restored && !caller->driverError)caller->driverError=0x502;
        }
    }
    // Native gleGenMipmaps tests nonzero and marks derived levels GPU-current.
    // Restoring the base does not produce those levels: keep its CPU path.
    return 0;
}
int modifyPipeline(void *shared,void *pipeline,uint32_t flags) {
    Lock lock(true);
    if(!accepting())return BadCodeModule;
    Object *parent=lookup(shared,SharedKind),*o=lookup(pipeline,PipelineKind);
    if(!parent || !o || o->parent!=parent)return BadValue;
    // GLE owns its dirty bits and PP data. Conservatively invalidate on every
    // valid native modification boundary, including flags0. Accepted frames
    // already own copies; never clear or write the borrowed engine state.
    invalidateStage(o);(void)flags;return Success;
}
int pipelineProgramInfo(void *context,void *pipeline,uint32_t request,uint32_t *info) {
    Lock lock(true);Object *caller=lookup(context,ContextKind),*o=lookup(pipeline,PipelineKind);
    if(!info)return BadAddress;
    if(!accepting())return BadCodeModule;
    if(!caller || !o || o->parent!=caller->parent)return BadValue;
    const uintptr_t output=(uintptr_t)info,maximum=~uintptr_t(0);
    if(output>maximum-sizeof(*info))return BadAddress;
    Object *inputs[2]={caller,o};
    for(unsigned i=0;i<2;++i) {
        const uintptr_t object=(uintptr_t)inputs[i];
        if(output<object+sizeof(Object) && object<output+sizeof(*info))return BadAddress;
    }
    // Original SGX delegates the request to glrGetSysPipelineProgramInfo,
    // a no-data hook in this firmware. Do not invent an SGX private record
    // or turn this metadata query into a successful shader admission check.
    (void)request;const uint32_t absent=0;memcpy(info,&absent,sizeof(absent));return Success;
}
int isTextureResident(void *shared,void *texture) {
    Lock lock(true);return accepting() && resident(lookup(shared,SharedKind),lookup(texture,TextureKind))?1:0;
}
int prepareTextureSurface(void *shared,void *texture,TegraGLDImage::Image &output,
                          const TegraGLDImage::Runtime *runtime) {
    Lock lock;Object *parent=lookup(shared,SharedKind),*o=lookup(texture,TextureKind);
    if(!accepting())return BadCodeModule;
    if(!parent || !o || o->parent!=parent)return BadValue;
    if(!o->descriptor)return BadAddress;
    return TegraGLDImage::prepare(o->descriptor,TegraGLDImage::DescriptorBytes,o->image,output,runtime)?Success:BadValue;
}
int createSampler(void *shared,void **output,const void *descriptor,void *state) {
    return createImage(SamplerKind,shared,output,descriptor,state);
}
int destroySampler(void *shared,void *sampler) {return destroyImage(SamplerKind,shared,sampler);}
int createVertexArray(void *shared,void **output,const void *descriptor,void *state) {
    return createImage(VertexArrayKind,shared,output,descriptor,state);
}
int modifyVertexArray(void *owner,void *array,uint32_t flags) {
    Lock lock(true);
    if(!accepting())return BadCodeModule;
    Object *parent=lookup(owner,SharedKind),*caller=lookup(owner,ContextKind),*o=lookup(array,VertexArrayKind);
    if(!parent && caller)parent=caller->parent;
    if(!parent || !o || o->parent!=parent)return BadValue;
    if(!o->descriptor || !o->state)return BadAddress;
    // Mercury's native notification returns success without a GPU update.
    // Packed descriptors are reread and snapshotted by each primitive path.
    (void)flags;return Success;
}
int flushVertexArray(void *owner,void *array,void *memory,void *buffer,uint32_t flags) {
    Lock lock(true);
    Object *parent=lookup(owner,SharedKind),*caller=lookup(owner,ContextKind),*o=lookup(array,VertexArrayKind);
    if(!parent && caller)parent=caller->parent;
    if(!accepting() || !parent || !o || o->parent!=parent)return 0;
    // A nonzero native result selects memory-plugin/GPU VA handling. No
    // native buffer pointer is imported here, and accepted draws already own
    // their packed bytes. Keep the generic CPU path for all request hints.
    (void)memory;(void)buffer;(void)flags;return 0;
}
int destroyVertexArray(void *shared,void *array) {return destroyImage(VertexArrayKind,shared,array);}
void reclaimVertexArray(void *shared,void *array) {reclaimImage(VertexArrayKind,shared,array);}
int createBuffer(void *shared,void **output,const void *descriptor,void *state) {
    return createImage(BufferKind,shared,output,descriptor,state);
}
int destroyBuffer(void *shared,void *buffer) {return destroyImage(BufferKind,shared,buffer);}
void reclaimBuffer(void *shared,void *buffer) {reclaimImage(BufferKind,shared,buffer);}
int createFramebuffer(void *shared,void **output,const void *descriptor,void *state) {
    return createImage(FramebufferKind,shared,output,descriptor,state);
}
int destroyFramebuffer(void *shared,void *framebuffer) {return destroyImage(FramebufferKind,shared,framebuffer);}
void reclaimFramebuffer(void *shared,void *framebuffer) {reclaimImage(FramebufferKind,shared,framebuffer);}
void discardFramebuffer(void *context,void *image,int32_t count,const uint32_t *attachments) {
    Lock lock;Object *caller=lookup(context,ContextKind),*framebuffer=lookup(image,FramebufferKind);
    if(!caller)return;
    if(!accepting() || !caller->parent || !caller->connection || caller->parent->resourcesUncertain ||
       count<0 || (count && (!attachments || (uint64_t)(uint32_t)count*4>
            (uint64_t)((uintptr_t)-1-(uintptr_t)attachments))) ||
       (image && (!framebuffer || framebuffer->parent!=caller->parent))) {
        if(!caller->driverError)caller->driverError=0x502;return;
    }
    bool color=false;
    for(int32_t i=0;i<count;++i) {
        uint32_t attachment;memcpy(&attachment,attachments+i,4);
        if(image) {
            if(attachment==0x8ce0)color=true;
            else if(attachment!=0x8d00 && attachment!=0x8d20) {
                if(!caller->driverError)caller->driverError=0x502;return;
            }
        }else if(attachment<0x1800 || attachment>0x1802) {
            if(!caller->driverError)caller->driverError=0x502;return;
        }
    }
    // Discard is a hint, not a clear or a completion boundary. The default
    // drawable has no driver-owned FBO cache. Depth/stencil-only discard
    // keeps color resources, and concurrent finish can retain the cache.
    if(!color || !framebuffer || caller->finishing)return;
    // Retire only this FBO's independent target token/reference. Its texture
    // retains current pixels; accepted jobs retain kernel leases. Reload
    // reconstructs the target cache from the unchanged native attachments.
    reclaimImageLocked(FramebufferKind,caller->parent,framebuffer);
    if(caller->parent->resourcesUncertain && !caller->driverError)caller->driverError=0x502;
}
int loadFramebuffer(void *shared,void *framebuffer) {
    Lock lock(true);Object *parent=lookup(shared,SharedKind),*o=lookup(framebuffer,FramebufferKind);
    int result=loadFramebuffer(parent,o)?1:0;
    // Opt-in, bounded native ABI diagnostics; never change completeness.
    static unsigned traces=0;
    if((!result || getenv("NEXUS7_GLD_TRACE")) && traces++<4) {
        fprintf(stderr,"[tegra-gld] framebuffer load=%d parent=%p object=%p uncertain=%u\n",
                result,parent,o,parent?parent->resourcesUncertain:0);
        const void *records[2]={o?o->descriptor:0,o?o->state:0};
        const unsigned lengths[2]={TegraGLDImage::FramebufferDescriptorBytes,TegraGLDImage::FramebufferStateBytes};
        for(unsigned r=0;r<2;++r)if(records[r]) {
            const uint8_t *p=(const uint8_t *)records[r];
            for(unsigned i=0;i<lengths[r];i+=16) {
                fprintf(stderr,"[tegra-gld] fbo %s %03x:",r?"state":"desc",i);
                for(unsigned j=i;j<i+16 && j<lengths[r];j+=4) {
                    uint32_t word;memcpy(&word,p+j,4);fprintf(stderr," %08x",word);
                }
                fprintf(stderr,"\n");
            }
        }
        Object *t=o && o->state?lookupWire(wireWord(o->state,0),TextureKind):0;
        if(t && t->parent==parent && t->descriptor) {
            TegraGLDImage::Candidate c;bool valid=candidate(t,c);
            fprintf(stderr,"[tegra-gld] texture=%p candidate=%u resource=%llu roles=%x\n",t,valid,(unsigned long long)t->resource.resource,t->resourceRoles);
            uint16_t type;memcpy(&type,t->descriptor,2);
            unsigned bytes=(type&0x1c00)==0x1000?TegraGLDImage::CpuDescriptorBytes:TegraGLDImage::DescriptorBytes;
            for(unsigned i=0;i<bytes;i+=16) {
                fprintf(stderr,"[tegra-gld] texture desc %03x:",i);
                for(unsigned j=i;j<i+16 && j<bytes;j+=4) {
                    uint32_t word;memcpy(&word,(const uint8_t *)t->descriptor+j,4);fprintf(stderr," %08x",word);
                }
                fprintf(stderr,"\n");
            }
        }
    }
    return result;
}
int prepareFramebufferSurface(void *shared,void *framebuffer,TegraGLDImage::Image &output,
                              const TegraGLDImage::Runtime *runtime) {
    Lock lock;if(!accepting())return BadCodeModule;
    return prepareFramebuffer(lookup(shared,SharedKind),lookup(framebuffer,FramebufferKind),output,runtime);
}
int prepareContextFramebuffer(void *context,bool draw,TegraGLDImage::Image &output,
                              const TegraGLDImage::Runtime *runtime) {
    Lock lock;if(!accepting())return BadCodeModule;
    Object *o=lookup(context,ContextKind);if(!o)return BadValue;
    uint32_t handle;memcpy(&handle,(const uint8_t *)o->privateState+(draw?0x1c0:0x1c4),4);
    return prepareFramebuffer(o->parent,lookupWire(handle,FramebufferKind),output,runtime);
}
static uint32_t submitTextureDraw(void *context,void *image,void *background,const uint32_t positions[16],
    const uint32_t uv[16],const uint32_t scissor[4],uint32_t flags,const uint32_t *opacity,TegraRender::Receipt &receipt) {
    Lock lock;using namespace TegraRender;
    Object *o=lookup(context,ContextKind),*texture=lookup(image,TextureKind);
    if(!o || !texture || texture->parent!=o->parent || !positions || !uv || !scissor)return BadArgument;
    Object *back=opacity?lookup(background,TextureKind):0;
    if(opacity && (!back || back->parent!=o->parent || *opacity>256))return BadArgument;
    if(!accepting() || o->quadUncertain || o->parent->resourcesUncertain)return NotReady;
    if(o->quadPending || o->finishing)return Busy;
    ImageComposite composite={};ImageQuad &q=composite.quad;q.version=Version;q.flags=flags;
    // Validate geometry before any kernel admission or borrowed state change.
    q.target=0x8000000100000001ULL;q.source=0x8000000100000002ULL;
    memcpy(q.positions,positions,sizeof(q.positions));memcpy(q.uv,uv,sizeof(q.uv));
    q.x=scissor[0];q.y=scissor[1];q.width=scissor[2];q.height=scissor[3];
    if(!validate(q))return BadArgument;
    uint32_t handle;memcpy(&handle,(const uint8_t *)o->privateState+0x1c0,4);
    Object *target=lookupWire(handle,FramebufferKind),*attachment=framebufferTexture(o->parent,target);
    TegraGLDImage::Candidate sourceCandidate,targetCandidate;
    if(!attachment || !candidate(texture,sourceCandidate) || sourceCandidate.kind!=3 || !candidate(attachment,targetCandidate) ||
       texture==attachment || (sourceCandidate.id && sourceCandidate.id==targetCandidate.id) ||
       q.x>targetCandidate.width || q.y>targetCandidate.height ||
       q.width>targetCandidate.width-q.x || q.height>targetCandidate.height-q.y)return BadArgument;
    if(opacity) {
        TegraGLDImage::Candidate backCandidate;
        if(!candidate(back,backCandidate) || backCandidate.kind!=3 || back==attachment ||
           (backCandidate.id && backCandidate.id==targetCandidate.id) ||
           backCandidate.width!=targetCandidate.width || backCandidate.height!=targetCandidate.height)return BadArgument;
    }
    if(opaqueTexture(attachment))q.flags|=OpaqueTargetAlpha;
    if(!loadTexture(o->parent,texture) || (back && !loadTexture(o->parent,back)) ||
       !loadFramebuffer(o->parent,target))return NotReady;
    q.target=target->resource.resource;q.source=texture->resource.resource;
    TegraGLDTransport::Session session={o->parent->connection,o->connection,0};Receipt pending={};
    uint32_t result;
    if(opacity) {
        composite.background=back->resource.resource;composite.opacity=*opacity;
        result=TegraGLDTransport::submitComposite(&session,composite,&pending);
    }else result=TegraGLDTransport::submitQuad(&session,q,&pending);
    if(result==TegraRender::Success) {
        markFramebufferWritten(o->parent,target);
        o->quadPending=true;o->quadFence=pending.fence;receipt=pending;
    }else if(result!=BadArgument && result!=NoMemory && result!=NotReady && result!=Busy) {
        markFramebufferWritten(o->parent,target);
        o->quadUncertain=true; // an accepted job may lack a valid receipt
    }
    return result;
}
uint32_t submitTextureQuad(void *context,void *image,const uint32_t positions[16],
    const uint32_t uv[16],const uint32_t scissor[4],uint32_t flags,TegraRender::Receipt &receipt) {
    return submitTextureDraw(context,image,0,positions,uv,scissor,flags,0,receipt);
}
uint32_t submitTextureComposite(void *context,void *image,void *background,const uint32_t positions[16],
    const uint32_t uv[16],const uint32_t scissor[4],uint32_t flags,uint32_t opacity,TegraRender::Receipt &receipt) {
    return submitTextureDraw(context,image,background,positions,uv,scissor,flags,&opacity,receipt);
}
uint32_t finishTextureQuad(void *context,TegraRender::Receipt &receipt) {
    Lock lock;Object *o=lookup(context,ContextKind);
    if(!o)return TegraRender::BadArgument;
    if(o->quadUncertain)return TegraRender::Error;
    if(o->finishing)return TegraRender::Busy;
    if(!o->quadPending)return TegraRender::NotReady;
    TegraGLDTransport::Session session={o->parent->connection,o->connection,0};
    uint32_t result=TegraGLDTransport::finish(&session);
    if(result==TegraRender::Success) {
        TegraRender::Receipt done={TegraRender::Version,o->quadFence};receipt=done;completeContext(o);
    }
    return result;
}
uint32_t flushContext(void *context) {
    Lock lock;Object *o=lookup(context,ContextKind);
    if(!o)return TegraRender::BadArgument;
    if(o->quadUncertain) {
        if(!o->driverError)o->driverError=0x502;
        return TegraRender::Error;
    }
    if(o->finishing)return TegraRender::Busy;
    // The entry boundary submitted the owned native prefix. Submission does
    // not retire its fence; completion remains a separate kernel query.
    return TegraRender::Success;
}
int flushObject(void *context,uint32_t kind,uint32_t flags,void *image) {
    Lock lock;Object *o=lookup(context,ContextKind);
    Object *binding=kind==1?lookup(image,TextureKind):kind==3?lookup(image,BufferKind):0;
    if(!o)return BadValue;
    int result=Success;
    if(!accepting())result=BadCodeModule;
    else if((kind!=1 && kind!=3) || (kind==1?flags!=0:flags>1))result=BadOperation;
    else if(!binding || binding->parent!=o->parent)result=BadValue;
    else if(o->quadUncertain || o->finishing || o->parent->resourcesUncertain)result=BadState;
    if(result && !o->driverError)o->driverError=0x502;
    // GLI image storage uses (1,0); original GLE buffer synchronization uses
    // (3,0) and (3,1) for read access. Buffer contents remain CPU-owned, and
    // accepted draws already copied vertices and own their image leases.
    // There is no deferred buffer upload. Flush never retires pending work.
    return result;
}
static uint32_t waitContextLocked(Object *o,Lock &lock) {
    if(!o)return TegraRender::BadArgument;
    if(flushNativeBatch()!=TegraRender::Success)return TegraRender::Error;
    if(o->quadUncertain) {
        if(!o->driverError)o->driverError=0x502;
        return TegraRender::Error;
    }
    if(o->finishing)return TegraRender::Busy;
    o->finishing=true;
    TegraGLDTransport::Session session={o->parent->connection,o->connection,0};
    // The finishing guard keeps the context and its parent/endpoint alive.
    // Never hold the registry mutex across IOKit or while retrying Pending:
    // other contexts, error queries and lifetime checks must remain usable.
    unsigned immediateRetries=8;
    for(;;) {
        lock.unlock();
        uint32_t result=TegraGLDTransport::finish(&session);
        // Small draws can finish during the IOKit round trip. Observe a
        // bounded number of those completions before paying a scheduler
        // tick per primitive; long jobs still yield without a busy loop.
        if(result==TegraRender::Pending) {
            if(immediateRetries)--immediateRetries;
            else usleep(1000);
        }
        lock.relock();
        if(result==TegraRender::Pending)continue;
        o->finishing=false;
        if(result==TegraRender::Success)completeContext(o);
        else if(!o->driverError)o->driverError=result==TegraRender::NoMemory?0x505:0x502;
        // Errors retain pending ownership; only proven completion retires it.
        return result;
    }
}
uint32_t waitContext(void *context) {
    Lock lock;return waitContextLocked(lookup(context,ContextKind),lock);
}
static uint32_t waitAdmissionLocked(Object *o,Lock &lock) {
    if(o->finishing || o->quadPending)return TegraRender::Busy;
    o->finishing=true; // pins the context, parent and connection across I/O
    uint32_t result;
    do {
        lock.unlock();
        result=TegraGLDTransport::surfaceBarrier(o->parent->connection);
        if(result==TegraRender::Pending)usleep(1000);
        lock.relock();
        if(!accepting() || o->quadUncertain || o->parent->resourcesUncertain) {result=TegraRender::NotReady;break;}
    }while(result==TegraRender::Pending);
    o->finishing=false;return result;
}
uint32_t finishContext(void *context) {
    // The native Mercury entry submits an accepted partial batch and waits
    // for its actual GPU fence and output publication.
    return waitContext(context);
}
int createFence(void *shared,void **output) {
    Lock lock;if(!output)return BadAddress;
    if(!accepting())return BadCodeModule;
    Object *parent=lookup(shared,SharedKind);if(!parent)return BadValue;
    if(parent->children==~0U)return BadAlloc;
    Object *fence=allocate(FenceKind,parent,0);if(!fence)return BadAlloc;
    // Mercury's fresh/cleared fence is already signaled until it is set.
    fence->fenceSignaled=true;*output=fence;return Success;
}
int destroyFence(void *shared,void *image) {
    Lock lock;Object *parent=fenceOwner(shared),*fence=lookup(image,FenceKind);
    if(!parent || !fence || fence->parent!=parent)return BadValue;
    if(fence->children)return BadState;
    clearFenceBinding(fence);dispose(fence);return Success;
}
void clearFence(void *shared,void *image) {
    Lock lock;Object *parent=fenceOwner(shared),*fence=lookup(image,FenceKind);
    if(!parent || !fence || fence->parent!=parent || fence->children)return;
    // Clearing the synchronization object does not retire any GPU resources.
    clearFenceBinding(fence);
}
void setFenceOnContext(void *context,void *image) {
    Lock lock;Object *caller=lookup(context,ContextKind),*fence=lookup(image,FenceKind);
    if(!caller)return;
    if(!accepting() || !fence || fence->parent!=caller->parent || fence->children ||
       caller->finishing || caller->quadUncertain || caller->parent->resourcesUncertain ||
       caller->children==~0U) {
        if(!caller->driverError)caller->driverError=0x502;return;
    }
    clearFenceBinding(fence);
    if(caller->quadPending) {
        ++caller->children;fence->fenceContext=caller;fence->fenceValue=caller->quadFence;
        fence->fenceSignaled=false;
    }
    // The entry boundary submitted the native prefix before binding its real
    // kernel fence. No pending write means this point is complete.
}
uint32_t getFenceStatus(void *shared,void *image) {
    Lock lock;Object *parent=fenceOwner(shared),*fence=lookup(image,FenceKind);
    if(!accepting() || !parent || !fence || fence->parent!=parent)return 0;
    if(fence->fenceSignaled)return 3;
    Object *producer=fence->fenceContext;
    if(!producer || producer->quadUncertain || parent->resourcesUncertain)return 0;
    if(producer->finishing)return 1;
    TegraGLDTransport::Session session={parent->connection,producer->connection,0};
    uint32_t result=TegraGLDTransport::finish(&session);
    if(result==TegraRender::Success) {completeContext(producer);return 3;}
    if(result==TegraRender::Pending)return 1;
    if(!producer->driverError)producer->driverError=result==TegraRender::NoMemory?0x505:0x502;
    return 0;
}
void waitForFenceOnContext(void *context,void *image) {
    Lock lock;Object *caller=lookup(context,ContextKind),*fence=lookup(image,FenceKind);
    if(!caller)return;
    if(!accepting() || !fence || fence->parent!=caller->parent ||
       caller->children==~0U || fence->children==~0U) {
        if(!caller->driverError)caller->driverError=0x502;return;
    }
    // A CPU wait conservatively implements the inter-context ordering point.
    // Keep caller/fence identities alive while completion drops the mutex.
    ++caller->children;++fence->children;
    uint32_t result=TegraRender::Success;
    while(!fence->fenceSignaled) {
        Object *producer=fence->fenceContext;
        if(!accepting() || !producer || producer->quadUncertain || caller->parent->resourcesUncertain) {
            result=TegraRender::Error;break;
        }
        if(producer->finishing) {
            // Another thread owns completion I/O. A tight mutex retry can
            // starve that thread; keep the pinned identities and yield with
            // the registry unlocked, just as for a pending kernel fence.
            lock.unlock();usleep(1000);lock.relock();continue;
        }
        result=waitContextLocked(producer,lock);
        if(result!=TegraRender::Success)break;
    }
    --fence->children;--caller->children;
    if(result!=TegraRender::Success && !caller->driverError)
        caller->driverError=result==TegraRender::NoMemory?0x505:0x502;
}
static int waitShareLocked(Object *shared,Lock &lock) {
    if(flushNativeBatch()!=TegraRender::Success)return BadState;
    for(;;) {
        Object *pending=0;bool finishing=false;
        for(Object *peer=library.objects;peer;peer=peer->next) {
            if(peer->kind!=ContextKind || peer->parent!=shared)continue;
            if(peer->quadUncertain)return BadState;
            finishing|=peer->finishing;
            if(peer->quadPending && !pending)pending=peer;
        }
        if(finishing) {
            // Shared-image access waits for existing finishers rather than
            // turning ordinary concurrent completion into a GL error. No
            // unpinned peer pointer survives this unlocked scheduling point.
            lock.unlock();usleep(1000);lock.relock();
            if(!accepting())return BadCodeModule;
            if(shared->resourcesUncertain)return BadState;
            continue;
        }
        if(!pending) {
            // No live peer owns outstanding work, but a destroyed context
            // can leave an orphaned kernel job writing a shared image. This
            // nonblocking poll also requires output cache/MC retirement.
            uint32_t status=TegraGLDTransport::surfaceBarrier(shared->connection);
            if(status==TegraRender::Success)return Success;
            if(status!=TegraRender::Pending)return status==TegraRender::NoMemory?BadAlloc:BadState;
            lock.unlock();usleep(1000);lock.relock();
            if(!accepting())return BadCodeModule;
            if(shared->resourcesUncertain)return BadState;
            continue;
        }
        uint32_t status=waitContextLocked(pending,lock);
        if(status!=TegraRender::Success)return status==TegraRender::NoMemory?BadAlloc:BadState;
        if(!accepting())return BadCodeModule;
        if(shared->resourcesUncertain)return BadState;
        // Rescan after I/O: an unpinned peer may have been destroyed. The
        // caller pins the shared owner and requested object across the wait.
    }
}
static uint32_t imageAlias(Object *parent,const TegraGLDImage::Image &image,
                           uint32_t roles,TegraRender::ImageResource &resource) {
    TegraRender::ImportSurface request={TegraRender::Version,image.id,roles,0};
    uint32_t result=TegraGLDTransport::importSurface(parent->connection,request,&resource);
    if(result) {
        if(result!=TegraRender::BadArgument && result!=TegraRender::NoMemory &&
           result!=TegraRender::NotReady && result!=TegraRender::Busy)parent->resourcesUncertain=true;
        return result;
    }
    if(!gpuImageMatches(image.geometry,resource.geometry)) {
        if(TegraGLDTransport::releaseImage(parent->connection,resource.resource))parent->resourcesUncertain=true;
        memset(&resource,0,sizeof(resource));return TegraRender::Error;
    }
    return TegraRender::Success;
}
static void releaseAlias(Object *parent,TegraRender::ImageResource &resource) {
    // An accepted job holds an independent kernel lease even after its
    // import token is released. Ambiguous ownership is left to share close.
    if(resource.resource && !parent->resourcesUncertain &&
       TegraGLDTransport::releaseImage(parent->connection,resource.resource))parent->resourcesUncertain=true;
    memset(&resource,0,sizeof(resource));
}
static uint32_t loadMipTexture(Object *parent,Object *texture,uint64_t &resource) {
    using namespace TegraRender;
    const void *descriptor=texture->descriptor;
    TegraGLDImage::CpuMipChain chain;
    const size_t bytes=TegraGLDImage::mipDescriptorBytes(descriptor,TegraGLDImage::DescriptorBytes);
    if(!accepting() || !texture->state || texture->gpuWritten || parent->resourcesUncertain ||
       !bytes || !TegraGLDImage::decodeMipChain(descriptor,bytes,chain))return BadArgument;
    uint8_t *state=(uint8_t *)texture->state;
    if(texture->mips && texture->mips->current && !state[0x10] &&
       !memcmp(&chain,&texture->mips->snapshot,sizeof(chain))) {
        resource=texture->mips->resource.resource;return Success;
    }
    uint32_t status=flushNativeBatch();
    if(status)return status;
    MipBacking *pending=(MipBacking *)calloc(1,sizeof(MipBacking));
    if(!pending)return NoMemory;
    TegraGLDImage::Image image;
    if(!TegraGLDImage::prepareMipChain(chain,pending->image,image))status=NoMemory;
    else status=imageAlias(parent,image,ImageTexture,pending->resource);
    if(!status) {
        // The old texture resource may still be leased by accepted draws.
        // Publish a fresh immutable chain and retire only its import token.
        releaseMipBacking(texture);
        if(parent->resourcesUncertain)status=Error;
    }
    if(status) {
        releaseAlias(parent,pending->resource);TegraGLDImage::release(pending->image);free(pending);
        return status;
    }
    pending->snapshot=chain;pending->current=true;texture->mips=pending;
    // GLE has one dirty byte for both paths. Keep an existing base-only
    // backing dirty independently when this upload consumes that notification.
    texture->cpuDirty|=state[0x10]!=0;
    memset(state+4,0,12);state[0x10]=0;
    resource=pending->resource.resource;return Success;
}
static uint32_t floatWord(float value) {uint32_t bits;memcpy(&bits,&value,4);return bits;}
static void copyRegion(TegraRender::ImageQuad &q,uint32_t targetWidth,uint32_t targetHeight,
    uint32_t x,uint32_t y,uint32_t width,uint32_t height,uint32_t sourceWidth,uint32_t sourceHeight,
    uint32_t sourceX,uint32_t sourceY) {
    q.x=x;q.y=y;q.width=width;q.height=height;
    float left=2.0f*(float)x/(float)targetWidth-1.0f;
    float right=2.0f*(float)(x+width)/(float)targetWidth-1.0f;
    float bottom=2.0f*(float)y/(float)targetHeight-1.0f;
    float top=2.0f*(float)(y+height)/(float)targetHeight-1.0f;
    float u0=(float)sourceX/(float)sourceWidth,u1=(float)(sourceX+width)/(float)sourceWidth;
    float v0=(float)sourceY/(float)sourceHeight,v1=(float)(sourceY+height)/(float)sourceHeight;
    for(unsigned i=0;i<4;++i) {
        q.positions[4*i]=floatWord(i&1?right:left);q.positions[4*i+1]=floatWord(i&2?top:bottom);
        q.positions[4*i+3]=0x3f800000;
        q.uv[4*i]=floatWord(i&1?u1:u0);q.uv[4*i+1]=floatWord(i&2?v1:v0);q.uv[4*i+3]=0x3f800000;
    }
}
int blitFramebuffer(void *context,int32_t sourceX,int32_t sourceY,int32_t width,int32_t height,
    float destinationX,float destinationY,float scaleX,float scaleY,uint32_t mask,uint32_t filter,uint32_t flags) {
    Lock lock;Object *caller=lookup(context,ContextKind);
    if(!accepting() || !caller || !caller->parent || !caller->connection || !caller->privateState ||
       caller->finishing || caller->quadUncertain || caller->parent->resourcesUncertain || flags ||
       mask!=0x4000U || (filter!=0x2600U && filter!=0x2601U) ||
       sourceX<0 || sourceY<0 || width<0 || height<0)return 0;
    const float inputs[4]={destinationX,destinationY,scaleX,scaleY};
    for(unsigned i=0;i<4;++i)if((floatWord(inputs[i])&0x7f800000U)==0x7f800000U)return 0;
    const uint32_t drawHandle=wireWord(caller->privateState,0x1c0),readHandle=wireWord(caller->privateState,0x1c4);
    Object *draw=lookupWire(drawHandle,FramebufferKind),*read=lookupWire(readHandle,FramebufferKind);
    Object *destination=framebufferTexture(caller->parent,draw),*source=framebufferTexture(caller->parent,read);
    TegraGLDImage::Candidate before[2];
    if(!destination || !source || destination==source || !candidate(destination,before[0]) || !candidate(source,before[1]) ||
       (before[0].id && before[0].id==before[1].id) || (uint32_t)sourceX>before[1].width ||
       (uint32_t)sourceY>before[1].height || (uint32_t)width>before[1].width-(uint32_t)sourceX ||
       (uint32_t)height>before[1].height-(uint32_t)sourceY)return 0;
    uint32_t scissor[4];
    TegraGLDRaster::Status clipped=TegraGLDRaster::decodeScissor(caller->common,TegraGLDRaster::CommonBytes,
        before[0].width,before[0].height,scissor);
    if(clipped!=TegraGLDRaster::Ready && clipped!=TegraGLDRaster::Empty)return 0;
    if(!width || !height || scaleX==0.0f || scaleY==0.0f || clipped==TegraGLDRaster::Empty)return 1;
    TegraRender::ImageQuad q={};q.version=TegraRender::Version;
    q.target=0x8000000100000001ULL;q.source=0x8000000100000002ULL;
    if(filter==0x2601U)q.flags|=TegraRender::LinearFilter;
    q.x=scissor[0];q.y=scissor[1];q.width=scissor[2];q.height=scissor[3];
    const float left=2.0f*destinationX/(float)before[0].width-1.0f;
    const float right=2.0f*(destinationX+(float)width*scaleX)/(float)before[0].width-1.0f;
    const float bottom=2.0f*destinationY/(float)before[0].height-1.0f;
    const float top=2.0f*(destinationY+(float)height*scaleY)/(float)before[0].height-1.0f;
    const float u0=(float)sourceX/(float)before[1].width,u1=(float)(sourceX+width)/(float)before[1].width;
    const float v0=(float)sourceY/(float)before[1].height,v1=(float)(sourceY+height)/(float)before[1].height;
    for(unsigned i=0;i<4;++i) {
        q.positions[4*i]=floatWord(i&1?right:left);q.positions[4*i+1]=floatWord(i&2?top:bottom);
        q.positions[4*i+3]=0x3f800000U;
        q.uv[4*i]=floatWord(i&1?u1:u0);q.uv[4*i+1]=floatWord(i&2?v1:v0);q.uv[4*i+3]=0x3f800000U;
    }
    if(!TegraRender::validate(q))return 0;
    // All identities survive unlocked completion I/O. Associations and
    // geometry are checked again before importing current borrowed storage.
    Object *guarded[5]={caller,draw,read,destination,source};
    for(unsigned i=0;i<5;++i)if(guarded[i]->children==~0U)return 0;
    for(unsigned i=0;i<5;++i)++guarded[i]->children;
    int waited=waitShareLocked(caller->parent,lock);
    for(unsigned i=0;i<5;++i)--guarded[i]->children;
    if(waited || !accepting() || caller->quadUncertain || caller->parent->resourcesUncertain ||
       wireWord(caller->privateState,0x1c0)!=drawHandle || wireWord(caller->privateState,0x1c4)!=readHandle ||
       framebufferTexture(caller->parent,draw)!=destination || framebufferTexture(caller->parent,read)!=source)return 0;
    TegraGLDImage::Candidate current[2];
    if(!candidate(destination,current[0]) || !candidate(source,current[1]) ||
       memcmp(before,current,sizeof(before)) || !loadFramebuffer(caller->parent,draw) ||
       !loadFramebuffer(caller->parent,read) || draw->resource.surface==read->resource.surface)return 0;
    TegraRender::ImageResource sampled={};
    if(imageAlias(caller->parent,read->image.image,TegraRender::ImageTexture,sampled))return 0;
    q.target=draw->resource.resource;q.source=sampled.resource;
    if(opaqueTexture(destination))q.flags|=TegraRender::OpaqueTargetAlpha;
    TegraGLDTransport::Session session={caller->parent->connection,caller->connection,0};
    TegraRender::Receipt receipt={};uint32_t result=TegraGLDTransport::submitQuad(&session,q,&receipt);
    if(result==TegraRender::Success) {
        markFramebufferWritten(caller->parent,draw);
        caller->quadPending=true;caller->quadFence=receipt.fence;
    }else if(result!=TegraRender::BadArgument && result!=TegraRender::NoMemory &&
             result!=TegraRender::NotReady && result!=TegraRender::Busy) {
        markFramebufferWritten(caller->parent,draw);
        caller->quadUncertain=true;if(!caller->driverError)caller->driverError=0x502;
    }
    releaseAlias(caller->parent,sampled);
    return result==TegraRender::Success?1:0;
}
int uploadTextureSubImage(void *context,void *image,uint32_t face,uint32_t level,
    int32_t x,int32_t y,int32_t z,int32_t width,int32_t height,int32_t depth,
    uint32_t format,uint32_t type,const void *data,uint32_t sourceAux,
    void *sourceBuffer,uint32_t storageHint) {
    Lock lock;Object *caller=lookup(context,ContextKind),*destination=lookup(image,TextureKind);
    if(!accepting() || !caller || !caller->parent || !caller->connection || !destination ||
       destination->parent!=caller->parent || !destination->descriptor || !destination->state ||
       caller->finishing || caller->quadUncertain || caller->parent->resourcesUncertain ||
       face || level || z || depth!=1 || x<0 || y<0 || width<=0 || height<=0 ||
       sourceAux || storageHint>1 || !data)return 0;
    Object *buffer=sourceBuffer?lookup(sourceBuffer,BufferKind):0;
    if(sourceBuffer && (!buffer || buffer->parent!=caller->parent))return 0;
    TegraGLDImage::CpuImage initial;
    if(!TegraGLDImage::decodeCpuLayout(destination->descriptor,TegraGLDImage::CpuDescriptorBytes,initial) ||
       (wireWord(destination->descriptor,0xd4)&~1U) ||
       (uint32_t)x>initial.width || (uint32_t)y>initial.height ||
       (uint32_t)width>initial.width-(uint32_t)x || (uint32_t)height>initial.height-(uint32_t)y ||
       type!=initial.type)return 0;
    bool rgbaPair=type==0x1401 && (format==0x1908 || format==0x80e1) &&
        (initial.format==0x1908 || initial.format==0x80e1);
    if(format!=initial.format && !rgbaPair)return 0;
    uint32_t element=TegraGLDImage::pixelBytes(format,type);
    uintptr_t common=(uintptr_t)caller->common,address=(uintptr_t)data;
    if(!element || common<0x810 || address>0xffffffffU)return 0;
    const void *engine=(const void *)(common-0x810);
    // This direct path has no pixel-transfer shader. Native transformed /
    // mapped inputs retain GLE conversion, as in its client-storage branch.
    if((wireWord(engine,0x4aa8)&0x1ffU) || (wireWord(engine,0x4aac)&0x00ff0ff1U))return 0;
    TegraGLDImage::Unpack2D unpack;
    if(!TegraGLDImage::decodeUnpack2D((const uint8_t *)engine+0x485c,32,
       (uint32_t)width,(uint32_t)height,format,type,unpack))return 0;
    uint32_t span=unpack.offset+unpack.bytes;
    if(buffer) {
        // gleHandleUnpackBufferInEngineNoSync has already converted the PBO
        // byte offset to base+offset. Validate that CPU pointer against the
        // registered buffer; never add its base again. Pixel-store skips
        // are applied below, once, as in glePixelStorageSettings.
        if(!bufferRange(buffer,(uint32_t)address,span))return 0;
    }
    if(address>0xffffffffU-span)return 0;
    address+=unpack.offset;
    TegraGLDImage::CpuImage pixels={(uint32_t)width,(uint32_t)height,format,(uint32_t)address,unpack.row,unpack.bytes,
        format==0x80e1?TegraDisplay::BGRA:TegraDisplay::RGBA,0,type};
    TegraGLDImage::Binding source={};TegraGLDImage::Image sourceImage;
    // Snapshot source pixels before dropping the registry lock. GLE may
    // immediately release client storage after a successful BOOL callback.
    if(!TegraGLDImage::preparePixels(pixels,source,sourceImage))return 0;
    if(caller->children==~0U || destination->children==~0U) {TegraGLDImage::release(source);return 0;}
    ++caller->children;++destination->children;
    int waited=waitShareLocked(caller->parent,lock);
    --destination->children;--caller->children;
    TegraGLDImage::CpuImage current;
    if(waited || !accepting() || caller->parent->resourcesUncertain ||
       !TegraGLDImage::decodeCpuLayout(destination->descriptor,TegraGLDImage::CpuDescriptorBytes,current) ||
       current.width!=initial.width || current.height!=initial.height || current.format!=initial.format ||
       current.type!=initial.type || current.generation!=initial.generation ||
       !loadTexture(caller->parent,destination)) {TegraGLDImage::release(source);return 0;}
    TegraRender::ImageResource sampled={},targetAlias={};
    if(imageAlias(caller->parent,sourceImage,TegraRender::ImageTexture,sampled)) {
        TegraGLDImage::release(source);return 0;
    }
    uint64_t target=destination->resource.resource;
    if(!(destination->resourceRoles&TegraRender::ImageTarget)) {
        // Logical alpha/luminance/packed textures still use a physical
        // RGBA backing. A private upload target role does not make their GL
        // format framebuffer-renderable or publish a new GL capability.
        if(imageAlias(caller->parent,destination->image.image,TegraRender::ImageTarget,targetAlias)) {
            releaseAlias(caller->parent,sampled);TegraGLDImage::release(source);return 0;
        }
        target=targetAlias.resource;
    }
    TegraRender::ImageQuad q={};q.version=TegraRender::Version;q.target=target;q.source=sampled.resource;
    if(opaqueTexture(destination))q.flags|=TegraRender::OpaqueTargetAlpha;
    copyRegion(q,current.width,current.height,(uint32_t)x,(uint32_t)y,(uint32_t)width,(uint32_t)height,
               (uint32_t)width,(uint32_t)height,0,0);
    TegraGLDTransport::Session session={caller->parent->connection,caller->connection,0};
    TegraRender::Receipt receipt={};uint32_t result=TegraGLDTransport::submitQuad(&session,q,&receipt);
    if(result==TegraRender::Success) {
        destination->gpuWritten=true;
        caller->quadPending=true;caller->quadFence=receipt.fence;
    }else if(result!=TegraRender::BadArgument && result!=TegraRender::NoMemory &&
             result!=TegraRender::NotReady && result!=TegraRender::Busy) {
        destination->gpuWritten=true;caller->quadUncertain=true;
        if(!caller->driverError)caller->driverError=0x502;
    }
    // Kernel leases keep both surface pins alive for accepted or uncertain
    // jobs, independently of these temporary tokens and CF references.
    releaseAlias(caller->parent,targetAlias);releaseAlias(caller->parent,sampled);
    TegraGLDImage::release(source);
    return result==TegraRender::Success?1:0;
}
int copyTextureSubImage(void *context,void *image,uint32_t face,uint32_t level,
    int32_t x,int32_t y,int32_t z,int32_t sourceX,int32_t sourceY,
    int32_t width,int32_t height,uint32_t flags) {
    Lock lock;Object *caller=lookup(context,ContextKind),*destination=lookup(image,TextureKind);
    if(!accepting() || !caller || !caller->parent || !caller->connection || !caller->privateState ||
       !destination || destination->parent!=caller->parent || caller->finishing ||
       caller->quadUncertain || caller->parent->resourcesUncertain || face || level || z || flags ||
       x<0 || y<0 || sourceX<0 || sourceY<0 || width<=0 || height<=0)return 0;
    TegraGLDImage::Candidate before;
    if(!candidate(destination,before) || before.kind!=3 ||
       (uint32_t)x>before.width || (uint32_t)y>before.height ||
       (uint32_t)width>before.width-(uint32_t)x || (uint32_t)height>before.height-(uint32_t)y)return 0;
    // Byte RGB8/RGBA8/BGRA8 copy targets; packed/narrow textures use native GLE
    // conversion. Native nonzero storage hints also remain on that path.
    uint16_t storage;memcpy(&storage,destination->descriptor,2);
    TegraGLDImage::CpuImage initial={};bool cpu=(storage&0x1c00)==0x1000;
    if(cpu && (!TegraGLDImage::decodeCpuLayout(destination->descriptor,
        TegraGLDImage::CpuDescriptorBytes,initial) || !TegraGLDImage::renderable(initial)))return 0;
    uint32_t readHandle=wireWord(caller->privateState,0x1c4);
    if(caller->children==~0U || destination->children==~0U)return 0;
    ++caller->children;++destination->children;
    int waited=waitShareLocked(caller->parent,lock);
    --destination->children;--caller->children;
    if(waited || !accepting() || caller->parent->resourcesUncertain ||
       readHandle!=wireWord(caller->privateState,0x1c4))return 0;
    // Re-resolve every borrowed association after completion I/O. Pinning
    // protected identities, not GLE's descriptor contents or current FBO.
    TegraGLDImage::Candidate current;
    if(!candidate(destination,current) || current.width!=before.width ||
       current.height!=before.height || current.kind!=before.kind || current.id!=before.id)return 0;
    if(cpu) {
        TegraGLDImage::CpuImage latest;
        if(!TegraGLDImage::decodeCpuLayout(destination->descriptor,TegraGLDImage::CpuDescriptorBytes,latest) ||
           latest.generation!=initial.generation || latest.format!=initial.format || latest.type!=initial.type)return 0;
    }
    Object *framebuffer=lookupWire(readHandle,FramebufferKind);
    Object *source=framebufferTexture(caller->parent,framebuffer);
    TegraGLDImage::Candidate from;
    if(!source || source==destination || !candidate(source,from) ||
       (from.id && from.id==current.id) || (uint32_t)sourceX>from.width || (uint32_t)sourceY>from.height ||
       (uint32_t)width>from.width-(uint32_t)sourceX || (uint32_t)height>from.height-(uint32_t)sourceY ||
       !loadTexture(caller->parent,destination) || !loadFramebuffer(caller->parent,framebuffer))return 0;
    if(destination->image.image.id==source->image.image.id ||
       source->resource.geometry.row!=TegraTexture::colorRow(from.width,source->resource.geometry.elementBytes))return 0;
    TegraRender::ImageResource targetAlias={},sourceAlias={};
    uint64_t target=destination->resource.resource,sampled=source->resource.resource;
    if(!(destination->resourceRoles&TegraRender::ImageTarget)) {
        if(imageAlias(caller->parent,destination->image.image,TegraRender::ImageTarget,targetAlias))return 0;
        target=targetAlias.resource;
    }
    if(!(source->resourceRoles&TegraRender::ImageTexture)) {
        if(imageAlias(caller->parent,source->image.image,TegraRender::ImageTexture,sourceAlias)) {
            releaseAlias(caller->parent,targetAlias);return 0;
        }
        sampled=sourceAlias.resource;
    }
    TegraRender::ImageQuad q={};q.version=TegraRender::Version;q.target=target;q.source=sampled;
    if(cpu && initial.format==0x1907)q.flags|=TegraRender::OpaqueTargetAlpha;
    copyRegion(q,current.width,current.height,(uint32_t)x,(uint32_t)y,(uint32_t)width,(uint32_t)height,
               from.width,from.height,(uint32_t)sourceX,(uint32_t)sourceY);
    TegraGLDTransport::Session session={caller->parent->connection,caller->connection,0};
    TegraRender::Receipt receipt={};uint32_t result=TegraGLDTransport::submitQuad(&session,q,&receipt);
    if(result==TegraRender::Success) {
        if(destination->cpuImage)destination->gpuWritten=true;
        caller->quadPending=true;caller->quadFence=receipt.fence;
    }else if(result!=TegraRender::BadArgument && result!=TegraRender::NoMemory &&
             result!=TegraRender::NotReady && result!=TegraRender::Busy) {
        if(destination->cpuImage)destination->gpuWritten=true;
        caller->quadUncertain=true;if(!caller->driverError)caller->driverError=0x502;
    }
    releaseAlias(caller->parent,sourceAlias);releaseAlias(caller->parent,targetAlias);
    return result==TegraRender::Success?1:0;
}
int copyTextureData(void *context,void *destinationImage,uint32_t destinationFace,uint32_t destinationLevel,
    void *sourceImage,uint32_t sourceFace,uint32_t sourceLevel,uint32_t flags) {
    Lock lock;Object *caller=lookup(context,ContextKind);
    Object *images[2]={lookup(destinationImage,TextureKind),lookup(sourceImage,TextureKind)};
    if(!accepting() || !caller || !caller->parent || !caller->connection || caller->finishing ||
       caller->quadUncertain || caller->parent->resourcesUncertain || !images[0] || !images[1] ||
       images[0]==images[1] || destinationFace || destinationLevel || sourceFace || sourceLevel || flags)return 0;
    TegraGLDImage::Candidate before[2];TegraGLDImage::CpuImage initial[2]={};bool cpu[2]={};
    for(unsigned i=0;i<2;++i) {
        Object *image=images[i];uint16_t storage;
        if(image->parent!=caller->parent || !image->descriptor || !image->state ||
           !candidate(image,before[i]) || before[i].kind!=3 || image->children==~0U)return 0;
        memcpy(&storage,image->descriptor,2);cpu[i]=(storage&0x1c00)==0x1000;
        if(cpu[i] && (!TegraGLDImage::decodeCpuLayout(image->descriptor,TegraGLDImage::CpuDescriptorBytes,initial[i]) ||
            !TegraGLDImage::renderable(initial[i])))return 0;
    }
    if(before[0].width!=before[1].width || before[0].height!=before[1].height ||
       (before[0].id && before[0].id==before[1].id) || caller->children==~0U)return 0;
    // A source written by another context must be complete before sampling.
    // Pin all identities across completion I/O, then re-read borrowed layouts.
    ++caller->children;++images[0]->children;++images[1]->children;
    int waited=waitShareLocked(caller->parent,lock);
    --images[1]->children;--images[0]->children;--caller->children;
    if(waited || !accepting() || caller->parent->resourcesUncertain)return 0;
    for(unsigned i=0;i<2;++i) {
        TegraGLDImage::Candidate latest;
        if(!candidate(images[i],latest) || latest.id!=before[i].id || latest.kind!=before[i].kind ||
           latest.width!=before[i].width || latest.height!=before[i].height)return 0;
        if(cpu[i]) {
            TegraGLDImage::CpuImage pixels;
            if(!TegraGLDImage::decodeCpuLayout(images[i]->descriptor,TegraGLDImage::CpuDescriptorBytes,pixels) ||
               pixels.generation!=initial[i].generation || pixels.format!=initial[i].format ||
               pixels.type!=initial[i].type)return 0;
        }
    }
    if(!loadTexture(caller->parent,images[1]) || !loadTexture(caller->parent,images[0]) ||
       images[0]->image.image.id==images[1]->image.image.id)return 0;
    TegraRender::ImageResource targetAlias={};uint64_t target=images[0]->resource.resource;
    if(!(images[0]->resourceRoles&TegraRender::ImageTarget)) {
        if(imageAlias(caller->parent,images[0]->image.image,TegraRender::ImageTarget,targetAlias))return 0;
        target=targetAlias.resource;
    }
    TegraRender::ImageQuad q={};q.version=TegraRender::Version;q.target=target;
    if(cpu[0] && initial[0].format==0x1907)q.flags|=TegraRender::OpaqueTargetAlpha;
    q.source=images[1]->resource.resource;
    copyRegion(q,before[0].width,before[0].height,0,0,before[0].width,before[0].height,
               before[1].width,before[1].height,0,0);
    TegraGLDTransport::Session session={caller->parent->connection,caller->connection,0};
    TegraRender::Receipt receipt={};uint32_t result=TegraGLDTransport::submitQuad(&session,q,&receipt);
    if(result==TegraRender::Success) {
        if(images[0]->cpuImage)images[0]->gpuWritten=true;
        caller->quadPending=true;caller->quadFence=receipt.fence;
    }else if(result!=TegraRender::BadArgument && result!=TegraRender::NoMemory &&
             result!=TegraRender::NotReady && result!=TegraRender::Busy) {
        if(images[0]->cpuImage)images[0]->gpuWritten=true;
        caller->quadUncertain=true;if(!caller->driverError)caller->driverError=0x502;
    }
    // Accepted jobs own kernel leases even after this temporary target alias
    // is released. Source/destination texture objects keep their own backing.
    releaseAlias(caller->parent,targetAlias);
    return result==TegraRender::Success?1:0;
}
int readFramebufferPixels(void *context,int32_t x,int32_t y,int32_t width,int32_t height,
    uint32_t format,uint32_t type,void *output,uint32_t flags,void *buffer) {
    Lock lock;Object *caller=lookup(context,ContextKind);
    if(!caller)return 0;
    // The original pack-buffer attempt carries a GLD buffer identity and an
    // offset, not a writable pixel pointer. BOOL0 makes GLE synchronize its
    // CPU allocation and call this same entry with buffer==0.
    if(buffer)return 0;
    int result=Success;
    uint32_t element=TegraGLDImage::pixelBytes(format,type);
    uintptr_t common=(uintptr_t)caller->common;
    if(!accepting() || !caller->parent || !caller->privateState || common<0x810 ||
       caller->parent->resourcesUncertain || caller->children==~0U || flags || !element ||
       x<0 || y<0 || width<0 || height<0 || width>TegraGLDImage::MaxDimension ||
       height>TegraGLDImage::MaxDimension)result=BadState;
    if(!result && (!width || !height))return 1;
    if(!output)result=BadAddress;
    if(!result) {
        ++caller->children;
        result=waitShareLocked(caller->parent,lock);
        if(!result) {
            // Resolve after completion I/O; only the pinned context survives
            // the unlocked wait. Never carry a borrowed FBO/texture pointer.
            uint32_t handle=wireWord(caller->privateState,0x1c4);
            Object *framebuffer=lookupWire(handle,FramebufferKind);
            if(!loadFramebuffer(caller->parent,framebuffer))result=BadState;
            else {
                // Original ReadPixels saves engine+483c, temporarily writes
                // its computed pack row there, clips/offsets output, calls
                // slot27, then restores the old row. Do not apply pack skips
                // or clip offsets a second time in the backend.
                const void *engine=(const void *)(common-0x810);
                uint32_t row=wireWord(engine,0x483c);
                if(!row) {
                    uint32_t length=wireWord(engine,0x4838),alignment=wireWord(engine,0x4854);
                    if(!length)length=(uint32_t)width;
                    if((alignment!=1 && alignment!=2 && alignment!=4 && alignment!=8) ||
                       length>(16384U-alignment+1)/element)result=BadState;
                    else row=(length*element+alignment-1)&~(alignment-1);
                }
                if(!result && !TegraGLDImage::readRegion(framebuffer->image,(uint32_t)x,(uint32_t)y,
                    (uint32_t)width,(uint32_t)height,format,type,output,row))result=BadState;
            }
        }
        --caller->children;
    }
    if(result && !caller->driverError)caller->driverError=result==BadAlloc?0x505:0x502;
    return result?0:1;
}
int finishObject(void *context,uint32_t kind,uint32_t flags,void *image) {
    Lock lock;Object *caller=lookup(context,ContextKind);
    Object *binding=kind==1?lookup(image,TextureKind):kind==3?lookup(image,BufferKind):0;
    if(!caller)return BadValue;
    int result=Success;
    if(!accepting())result=BadCodeModule;
    else if((kind!=1 && kind!=3) || flags)result=BadOperation;
    else if(!binding || binding->parent!=caller->parent)result=BadValue;
    else if(caller->parent->resourcesUncertain || caller->children==~0U || binding->children==~0U)
        result=BadState;
    if(!result) {
        // Original GLE calls (context,3,0,buffer) before its CPU update. Drain
        // same-share queues conservatively, as with the texture finish path.
        ++caller->children;++binding->children;
        result=waitShareLocked(caller->parent,lock);
        if(!result && kind==1 && binding->cpuImage && binding->gpuWritten) {
            // If GLE already has a complete CPU destination, synchronize it
            // before a following CPU edit. Otherwise the later restore-data
            // callback will copy after GLE allocates that destination.
            TegraGLDImage::CpuImage destination;
            if(TegraGLDImage::decodeCpuDestination(binding->descriptor,TegraGLDImage::CpuDescriptorBytes,destination) &&
               !restoreUploadLocked(caller->parent,binding,lock))result=BadState;
        }
        --binding->children;--caller->children;
    }
    if(result && !caller->driverError)caller->driverError=result==BadAlloc?0x505:0x502;
    return result;
}
int testObject(void *context,uint32_t kind,uint32_t flags,void *image) {
    Lock lock;Object *caller=lookup(context,ContextKind);
    Object *binding=kind==1?lookup(image,TextureKind):kind==3?lookup(image,BufferKind):0;
    if(!accepting() || !caller || !caller->parent || !binding || binding->parent!=caller->parent ||
       flags>1 || caller->parent->resourcesUncertain)return 0;
    // Buffer objects retain only GLE CPU storage. Accepted draws already
    // own their packed vertex copy; no GPU command reads that native buffer.
    // Mercury likewise returns BOOL1 for a buffer with no GPU resource.
    if(kind==3)return 1;
    // Each query is nonblocking. Conservatively require every same-share
    // queue to retire, since objects carry no separate per-access fences.
    for(Object *peer=library.objects;peer;peer=peer->next) {
        if(peer->kind!=ContextKind || peer->parent!=caller->parent)continue;
        if(peer->finishing)return 0;
        if(peer->quadUncertain){if(!caller->driverError)caller->driverError=0x502;return 0;}
        if(!peer->quadPending)continue;
        TegraGLDTransport::Session session={peer->parent->connection,peer->connection,0};
        uint32_t result=TegraGLDTransport::finish(&session);
        if(result==TegraRender::Pending)return 0;
        if(result!=TegraRender::Success) {
            if(!caller->driverError)caller->driverError=result==TegraRender::NoMemory?0x505:0x502;
            return 0;
        }
        completeContext(peer);
    }
    uint32_t result=TegraGLDTransport::surfaceBarrier(caller->parent->connection);
    if(result==TegraRender::Success)return 1;
    if(result!=TegraRender::Pending && !caller->driverError)
        caller->driverError=result==TegraRender::NoMemory?0x505:0x502;
    return 0;
}
int waitObject(void *shared,uint32_t kind,uint32_t flags,void *buffer) {
    Lock lock;Object *owner=lookup(shared,SharedKind),*binding=lookup(buffer,BufferKind);
    // libGFXShared passes the gldCreateShareGroup result from record+128,
    // not a context. Only its verified buffer mode (3,0) is supported here.
    if(!accepting())return BadCodeModule;
    if(kind!=3 || flags)return BadOperation;
    if(!owner || !binding || binding->parent!=owner)return BadValue;
    if(owner->resourcesUncertain || owner->children==~0U || binding->children==~0U)return BadState;
    ++owner->children;++binding->children;
    int result=waitShareLocked(owner,lock);
    --binding->children;--owner->children;
    return result;
}
void presentFramebufferData(void *context,uint32_t flags) {
    Lock lock;Object *o=lookup(context,ContextKind);
    if(!o)return; // never follow an unregistered caller's state
    // Original ARMv7 GLEngine uses this as a producer flush boundary, with
    // flags=0 and no return-value test. Native SGX543 implements a pure no-op.
    // The entry boundary submits our owned prefix without waiting for GPU
    // completion or claiming a drawable swap. Keep failures in GL's latch.
    if((flags || o->quadUncertain || o->finishing) && !o->driverError)o->driverError=0x502;
}
uint32_t reclaimContext(void *context) {
    Lock lock;Object *o=lookup(context,ContextKind);
    if(!o)return TegraRender::BadArgument;
    if(!accepting() || !o->parent || o->quadUncertain || o->parent->resourcesUncertain)return TegraRender::NotReady;
    if(o->finishing)return TegraRender::Busy;
    // Uploaded requests own complete shader/constant snapshots. Discard the
    // share's optional CPU stage caches without replaying or retiring queued
    // work. Borrowed native PP and the GLE packing window stay alive; a future
    // draw recompiles from current descriptors and rebinds current uniforms.
    for(Object *pipeline=library.objects;pipeline;pipeline=pipeline->next)
        if(pipeline->kind==PipelineKind && pipeline->parent==o->parent)invalidateStage(pipeline);
    return TegraRender::Success;
}
static uint32_t submitProgramDraw(Object *o,const ProgramQuad &q,TegraRender::Receipt &receipt,
                                 const TegraGLDShader::Runtime *runtime,bool nativeTextures=false,
                                 TegraGLDRaster::Blend blend=TegraGLDRaster::Copy,bool dither=false,
                                 const int32_t *viewport=0,uint32_t colorMask=15,uint32_t facing=0,
                                 const TegraGLDRaster::BlendState *generic=0,const uint32_t *depthRange=0,
                                 const TegraAttachment::State *depthStencil=0,const uint32_t *polygonOffset=0,
                                 Lock *completion=0) {
    using namespace TegraRender;uint32_t primitive=0;
    static TegraGLDProfile::Totals drawProfile={};
    TegraGLDProfile::Sample profile(drawProfile,"draw",7);
    if(facing&~(TegraGLDRaster::CullFront|TegraGLDRaster::CullBack|TegraGLDRaster::FrontClockwise))return BadArgument;
    Object *vp=lookup(q.vertexPipeline,PipelineKind),
           *fp=lookup(q.fragmentPipeline,PipelineKind);
    if(!o || !vp || !fp || vp->parent!=o->parent || fp->parent!=o->parent ||
       (q.primitiveFlags!=0x8002 && q.primitiveFlags!=2) ||
       !encodeProgramPrimitive(q.primitiveMode,q.vertexCount,primitive) ||
       !q.descriptor || !q.packed)return BadArgument;
    if(!accepting() || o->quadUncertain || o->parent->resourcesUncertain)return NotReady;
    if((o->quadPending && !completion) || o->finishing)return Busy;
    OwnedProgramFrame owned;if(!owned.frame)return NoMemory;
    ProgramFrame &f=*owned.frame;int status=compile(vp,f.vertex,runtime,completion!=0);
    if(!status)status=compile(fp,f.fragment,runtime,completion!=0);
    if(status)return status==BadAlloc?NoMemory:BadArgument;
    if(f.fragment.stage!=4)return BadArgument;
    TegraGLDFragment::Status blending=TegraGLDFragment::Compiled;
    switch(blend) {
    case TegraGLDRaster::Copy:break;
    case TegraGLDRaster::Generic:
        if(!generic)return BadArgument;
        blending=TegraGLDFragment::generalBlend(f.fragment.code.fragment,*generic);break;
    case TegraGLDRaster::Clear:blending=TegraGLDFragment::clearBlend(f.fragment.code.fragment);break;
    case TegraGLDRaster::KeepDestination:blending=TegraGLDFragment::keepDestination(f.fragment.code.fragment);break;
    case TegraGLDRaster::Subtract:blending=TegraGLDFragment::subtract(f.fragment.code.fragment,false,TegraGLDFragment::SubtractSame);break;
    case TegraGLDRaster::SubtractOppositeAlpha:blending=TegraGLDFragment::subtract(f.fragment.code.fragment,false,TegraGLDFragment::SubtractOpposite);break;
    case TegraGLDRaster::SubtractAddAlpha:blending=TegraGLDFragment::subtract(f.fragment.code.fragment,false,TegraGLDFragment::SubtractAdd);break;
    case TegraGLDRaster::SubtractSourceAlpha:blending=TegraGLDFragment::subtract(f.fragment.code.fragment,false,TegraGLDFragment::SubtractSource);break;
    case TegraGLDRaster::SubtractDestinationAlpha:blending=TegraGLDFragment::subtract(f.fragment.code.fragment,false,TegraGLDFragment::SubtractDestination);break;
    case TegraGLDRaster::SubtractOverAlpha:blending=TegraGLDFragment::subtract(f.fragment.code.fragment,false,TegraGLDFragment::SubtractOver);break;
    case TegraGLDRaster::ReverseSubtract:blending=TegraGLDFragment::subtract(f.fragment.code.fragment,true,TegraGLDFragment::SubtractSame);break;
    case TegraGLDRaster::ReverseSubtractOppositeAlpha:blending=TegraGLDFragment::subtract(f.fragment.code.fragment,true,TegraGLDFragment::SubtractOpposite);break;
    case TegraGLDRaster::ReverseSubtractAddAlpha:blending=TegraGLDFragment::subtract(f.fragment.code.fragment,true,TegraGLDFragment::SubtractAdd);break;
    case TegraGLDRaster::ReverseSubtractSourceAlpha:blending=TegraGLDFragment::subtract(f.fragment.code.fragment,true,TegraGLDFragment::SubtractSource);break;
    case TegraGLDRaster::ReverseSubtractDestinationAlpha:blending=TegraGLDFragment::subtract(f.fragment.code.fragment,true,TegraGLDFragment::SubtractDestination);break;
    case TegraGLDRaster::ReverseSubtractOverAlpha:blending=TegraGLDFragment::subtract(f.fragment.code.fragment,true,TegraGLDFragment::SubtractOver);break;
    case TegraGLDRaster::Multiply:blending=TegraGLDFragment::multiply(f.fragment.code.fragment,TegraGLDFragment::MultiplyProduct);break;
    case TegraGLDRaster::MultiplySourceAlpha:blending=TegraGLDFragment::multiply(f.fragment.code.fragment,TegraGLDFragment::MultiplySourceAlpha);break;
    case TegraGLDRaster::MultiplyDestinationAlpha:blending=TegraGLDFragment::multiply(f.fragment.code.fragment,TegraGLDFragment::MultiplyDestinationAlpha);break;
    case TegraGLDRaster::MultiplyOverAlpha:blending=TegraGLDFragment::multiply(f.fragment.code.fragment,TegraGLDFragment::MultiplyOverAlpha);break;
    case TegraGLDRaster::MultiplyWithDestinationAlpha:blending=TegraGLDFragment::multiplyOver(f.fragment.code.fragment,false);break;
    case TegraGLDRaster::MultiplyWithOverAlpha:blending=TegraGLDFragment::multiplyOver(f.fragment.code.fragment,true);break;
    case TegraGLDRaster::Minimum:blending=TegraGLDFragment::extrema(f.fragment.code.fragment,false,TegraGLDFragment::ExtremaSame);break;
    case TegraGLDRaster::Maximum:blending=TegraGLDFragment::extrema(f.fragment.code.fragment,true,TegraGLDFragment::ExtremaSame);break;
    case TegraGLDRaster::MinimumMaximumAlpha:blending=TegraGLDFragment::extrema(f.fragment.code.fragment,false,TegraGLDFragment::ExtremaOpposite);break;
    case TegraGLDRaster::MaximumMinimumAlpha:blending=TegraGLDFragment::extrema(f.fragment.code.fragment,true,TegraGLDFragment::ExtremaOpposite);break;
    case TegraGLDRaster::MinimumSourceAlpha:blending=TegraGLDFragment::extrema(f.fragment.code.fragment,false,TegraGLDFragment::ExtremaSource);break;
    case TegraGLDRaster::MaximumSourceAlpha:blending=TegraGLDFragment::extrema(f.fragment.code.fragment,true,TegraGLDFragment::ExtremaSource);break;
    case TegraGLDRaster::MinimumDestinationAlpha:blending=TegraGLDFragment::extrema(f.fragment.code.fragment,false,TegraGLDFragment::ExtremaDestination);break;
    case TegraGLDRaster::MaximumDestinationAlpha:blending=TegraGLDFragment::extrema(f.fragment.code.fragment,true,TegraGLDFragment::ExtremaDestination);break;
    case TegraGLDRaster::MinimumOverAlpha:blending=TegraGLDFragment::extrema(f.fragment.code.fragment,false,TegraGLDFragment::ExtremaOver);break;
    case TegraGLDRaster::MaximumOverAlpha:blending=TegraGLDFragment::extrema(f.fragment.code.fragment,true,TegraGLDFragment::ExtremaOver);break;
    case TegraGLDRaster::PremultipliedSourceOver:blending=TegraGLDFragment::sourceOver(f.fragment.code.fragment);break;
    case TegraGLDRaster::StraightSourceOver:blending=TegraGLDFragment::sourceAlphaOver(f.fragment.code.fragment,false);break;
    case TegraGLDRaster::StraightSourceOverSeparateAlpha:blending=TegraGLDFragment::sourceAlphaOver(f.fragment.code.fragment,true);break;
    case TegraGLDRaster::Additive:blending=TegraGLDFragment::additive(f.fragment.code.fragment,false,false);break;
    case TegraGLDRaster::SourceAlphaAdditive:blending=TegraGLDFragment::additive(f.fragment.code.fragment,true,false);break;
    case TegraGLDRaster::SourceAlphaAdditiveSeparateAlpha:blending=TegraGLDFragment::additive(f.fragment.code.fragment,true,true);break;
    case TegraGLDRaster::Screen:blending=TegraGLDFragment::screen(f.fragment.code.fragment);break;
    case TegraGLDRaster::DestinationOver:blending=TegraGLDFragment::porterDuff(f.fragment.code.fragment,TegraGLDFragment::DestinationOver);break;
    case TegraGLDRaster::SourceIn:blending=TegraGLDFragment::porterDuff(f.fragment.code.fragment,TegraGLDFragment::SourceIn);break;
    case TegraGLDRaster::SourceOut:blending=TegraGLDFragment::porterDuff(f.fragment.code.fragment,TegraGLDFragment::SourceOut);break;
    case TegraGLDRaster::DestinationIn:blending=TegraGLDFragment::porterDuff(f.fragment.code.fragment,TegraGLDFragment::DestinationIn);break;
    case TegraGLDRaster::DestinationOut:blending=TegraGLDFragment::porterDuff(f.fragment.code.fragment,TegraGLDFragment::DestinationOut);break;
    case TegraGLDRaster::SourceAtop:blending=TegraGLDFragment::porterDuff(f.fragment.code.fragment,TegraGLDFragment::SourceAtop);break;
    case TegraGLDRaster::DestinationAtop:blending=TegraGLDFragment::porterDuff(f.fragment.code.fragment,TegraGLDFragment::DestinationAtop);break;
    case TegraGLDRaster::ExclusiveOr:blending=TegraGLDFragment::porterDuff(f.fragment.code.fragment,TegraGLDFragment::ExclusiveOr);break;
    default:return BadArgument;
    }
    if(blending!=TegraGLDFragment::Compiled)
        return traceFailure("program blend",BadArgument,blending,blend);
    if(TegraGLDFragment::colorMask(f.fragment.code.fragment,colorMask)!=TegraGLDFragment::Compiled)
        return traceFailure("program color mask",BadArgument,colorMask);
    const uint32_t targetHandle=wireWord(o->privateState,0x1c0);
    Object *target=lookupWire(targetHandle,FramebufferKind),*depth=0,*stencil=0;
    TegraGLDImage::Candidate targetCandidate;
    Object *attachment=framebufferTexture(o->parent,target,&targetCandidate,&depth,&stencil);
    const bool opaqueTarget=opaqueTexture(attachment);
    if(opaqueTarget) {
        if(TegraGLDFragment::opaqueAlpha(f.fragment.code.fragment)!=TegraGLDFragment::Compiled)return BadArgument;
        dither=false;
    }
    profile.mark(); // Compiled stages, blend and target-alpha patch.
    TegraGLDShader::Status uniformStatus=TegraGLDShader::bindUniforms(f.vertex,q.vertexVectors,q.vertexBytes,f.vertexUniforms,true);
    if(uniformStatus!=TegraGLDShader::Compiled)
        return traceFailure("program vertex uniforms",BadArgument,uniformStatus,q.vertexBytes);
    uniformStatus=TegraGLDShader::bindUniforms(f.fragment,q.fragmentVectors,q.fragmentBytes,f.fragmentUniforms,true);
    if(uniformStatus!=TegraGLDShader::Compiled)
        return traceFailure("program fragment uniforms",BadArgument,uniformStatus,q.fragmentBytes);
    profile.mark(); // Current uniforms.
    TegraGPUProgram::Layout program;
    const unsigned programSlot=(f.vertex.code.vertex.instructionCount+
        37*f.fragment.code.fragment.batchCount+7*f.fragment.code.fragment.uniformCount+
        f.fragment.code.fragment.samplerCount)&3U;
    TegraGPUProgram::PreparedUpload &drawProgram=drawPrograms[programSlot];
    if(drawProgram.prepare(f.vertex,f.fragment,f.vertexUniforms,f.fragmentUniforms)!=TegraGPUProgram::Valid)
        return traceFailure("program shader validation",BadArgument);
    const uint64_t programGeneration=validatedProgramGeneration(programSlot,drawProgram.reusedCode());
    if(!drawProgram.information(program))
        return traceFailure("program shader validation",BadArgument);
    profile.mark(); // Independent user-side program validation.
    TegraGLDVertexData::Layout vertices;
    TegraGLDVertexData::Status vertexStatus=packedLayouts.decode(q.descriptor,q.descriptorBytes,vertices);
    if(vertexStatus!=TegraGLDVertexData::Decoded)
        return traceFailure("program vertex layout",BadArgument,vertexStatus,q.descriptorBytes,wireWord(q.descriptor,0));
    vertexStatus=(primitive&ProgramPackedList)?
        TegraGLDVertexData::unpackList(vertices,q.packed,q.packedBytes,program.attributeMask,q.vertexCount,f.attributes):
        TegraGLDVertexData::unpackPrimitive(vertices,q.packed,q.packedBytes,program.attributeMask,q.vertexCount,f.attributes);
    if(vertexStatus!=TegraGLDVertexData::Decoded)
        return traceFailure("program vertex unpack",BadArgument,vertexStatus,vertices.attributeMask,program.attributeMask,q.packedBytes);
    // Native draws may append while an earlier draw is pending. Acceptance
    // transfers this complete immutable frame and image leases to the kernel;
    // no borrowed GL object survives a wait or a later native Begin.
    Object *textures[16]={};f.linearMask=q.linearMask;
    for(unsigned slot=0;slot<16;++slot)if(program.samplerMask&(1U<<slot)) {
        unsigned unit=f.fragmentUniforms.samplerUnits[slot];if(unit>=16)return BadArgument;
        bool linear=false,magLinear=false;uint32_t wrap[2]={},mip=0;
        textures[unit]=nativeTextures?currentTexture(o,unit,linear,wrap,&magLinear,&mip):lookup(q.textures[unit],TextureKind);
        if(!textures[unit] || textures[unit]->parent!=o->parent)
            return traceFailure("program sampler binding",BadArgument,slot,unit,program.samplerMask);
        if(nativeTextures && linear)f.linearMask|=1U<<unit;
        if(nativeTextures?magLinear:((q.linearMask&(1U<<unit))!=0))f.magLinearMask|=1U<<unit;
        f.samplerWrap[0]|=wrap[0]<<(2*unit);f.samplerWrap[1]|=wrap[1]<<(2*unit);
        if(mip&1U)f.samplerMips|=1U<<unit;
        if(mip&2U)f.samplerMips|=1U<<(16+unit);
        f.textureMask|=1U<<unit;f.textures[unit]=0x8000000100000002ULL+unit;
    }
    f.version=Version;f.flags=primitive|(dither?ProgramDither:0);f.target=0x8000000100000001ULL;
    if(facing&TegraGLDRaster::CullFront)f.flags|=ProgramCullFront;
    if(facing&TegraGLDRaster::CullBack)f.flags|=ProgramCullBack;
    if(facing&TegraGLDRaster::FrontClockwise)f.flags|=ProgramFrontClockwise;
    if(f.samplerWrap[0] || f.samplerWrap[1])f.flags|=ProgramSamplerWrap;
    if(f.samplerMips)f.flags|=ProgramMipmaps;
    if(f.magLinearMask!=f.linearMask)f.flags|=ProgramSeparateFilters;
    else f.magLinearMask=0;
    f.x=q.scissor[0];f.y=q.scissor[1];f.width=q.scissor[2];f.height=q.scissor[3];
    // Uniform binding and vertex packing operate on this draw's owned
    // state while holding the registry lock. Reuse the attachment resolution.
    if(!attachment || f.x>targetCandidate.width || f.y>targetCandidate.height ||
       f.width>targetCandidate.width-f.x || f.height>targetCandidate.height-f.y)
        return traceFailure("program target bounds",BadArgument,f.x,f.y,f.width,f.height);
    if(viewport && (viewport[0] || viewport[1] || viewport[2]!=(int32_t)targetCandidate.width ||
                    viewport[3]!=(int32_t)targetCandidate.height)) {
        f.flags|=ProgramViewport;memcpy(f.viewport,viewport,sizeof(f.viewport));
    }
    if(depthRange && (depthRange[0] || depthRange[1]!=ProgramDepthRangeOne)) {
        f.flags|=ProgramDepthRange;memcpy(f.depthRange,depthRange,sizeof(f.depthRange));
    }
    if(polygonOffset && (polygonOffset[0] || polygonOffset[1])) {
        f.flags|=ProgramPolygonOffset;memcpy(f.polygonOffset,polygonOffset,sizeof(f.polygonOffset));
    }
    if(depthStencil && !TegraAttachment::zero(*depthStencil)) {
        if(!TegraAttachment::validate(*depthStencil) ||
           (depthStencil->depthTest && !depth) || (depthStencil->stencilTest && !stencil))return BadArgument;
        f.flags|=ProgramDepthStencil;f.depthStencil=*depthStencil;
        f.depth=depthStencil->depthTest?0x8000000100000012ULL:0;
        f.stencil=depthStencil->stencilTest?0x8000000100000013ULL:0;
    }
    // The owned shader/uniform bytes checked above have not changed while
    // resolving raster state. Validate the new vertices and bindings without
    // walking both shader instruction streams again.
    if(validateProgramFrameState(f,program)!=TegraRender::Success)
        return traceFailure("program frame validation",BadArgument,f.flags,f.textureMask,f.width,f.height);
    static unsigned tracedPrograms;
    const char *traceMode=getenv("NEXUS7_GL_TRACE");
    if(tracedPrograms<1024 && traceMode && strcmp(traceMode,"shaders") && strcmp(traceMode,"profile")) {
        ++tracedPrograms;
        fprintf(stderr,"[tegra-gld] frame=%u target=%u/%ux%u flags=%x attrs=%x samples=%x bounds=%u,%u,%u,%u\n",
            tracedPrograms,targetCandidate.id,targetCandidate.width,targetCandidate.height,
            f.flags,program.attributeMask,program.samplerMask,f.x,f.y,f.width,f.height);
        for(unsigned slot=0;slot<16;++slot)if(program.attributeMask&(1U<<slot))for(unsigned v=0;v<q.vertexCount;++v) {
            uint32_t value[4];
            const size_t offset=programAttributeWordOffset(f.flags,program.attributeMask,slot)+v*4;
            memcpy(value,(const uint8_t *)f.attributes+offset*sizeof(uint32_t),sizeof(value));
            fprintf(stderr,"[tegra-gld] vertex slot=%u index=%u data=%08x,%08x,%08x,%08x\n",slot,v,
                value[0],value[1],value[2],value[3]);
        }
        for(unsigned unit=0;unit<16;++unit)if(textures[unit]) {
            TegraGLDImage::Candidate source;
            if(candidate(textures[unit],source))fprintf(stderr,
                "[tegra-gld] sample unit=%u surface=%u kind=%u size=%ux%u wrap=%u,%u linear=%u,%u\n",
                unit,source.id,source.kind,source.width,source.height,
                (f.samplerWrap[0]>>(2*unit))&3U,(f.samplerWrap[1]>>(2*unit))&3U,
                (f.linearMask>>unit)&1U,(f.magLinearMask>>unit)&1U);
        }
        if(targetCandidate.width==800 && targetCandidate.height==1280) {
            for(unsigned i=0;i<16 && i<f.vertexUniforms.vertexCount;++i)
                fprintf(stderr,"[tegra-gld] vertex uniform=%u data=%08x,%08x,%08x,%08x\n",i,
                    f.vertexUniforms.vertex[i][0],f.vertexUniforms.vertex[i][1],
                    f.vertexUniforms.vertex[i][2],f.vertexUniforms.vertex[i][3]);
        }
        for(unsigned i=0;tracedPrograms<=8 && i<f.vertex.code.vertex.instructionCount;++i)
            fprintf(stderr,"[tegra-gld] VPE %u %08x,%08x,%08x,%08x\n",i,
                f.vertex.code.vertex.words[i][0],f.vertex.code.vertex.words[i][1],
                f.vertex.code.vertex.words[i][2],f.vertex.code.vertex.words[i][3]);
    }
    // Resolve every active GL texture unit and reject physical feedback before
    // imports or changes to native dirty/completeness state.
    for(unsigned unit=0;unit<16;++unit)if(textures[unit]) {
        TegraGLDImage::Candidate source;
        if(!candidate(textures[unit],source) || source.kind!=3 || textures[unit]==attachment ||
           (source.id && source.id==targetCandidate.id))
            return traceFailure("program source layout",BadArgument,unit,wireHalf(textures[unit]->descriptor,0),wireWord(textures[unit]->descriptor,0xb0),wireWord(textures[unit]->descriptor,0xd4));
        uint32_t wrap=((f.samplerWrap[0]|f.samplerWrap[1])>>(2*unit))&3U;
        if(wrap && ((source.width&(source.width-1)) || (source.height&(source.height-1))))
            return traceFailure("program NPOT wrap",BadArgument,unit,wrap,source.width,source.height);
    }
    profile.mark(); // Vertices, raster and current resource associations.
    for(unsigned unit=0;unit<16;++unit)if(textures[unit]) {
        if(f.samplerMips&(1U<<unit)) {
            uint32_t result=loadMipTexture(o->parent,textures[unit],f.textures[unit]);
            if(result)return traceFailure("texture mip load",result,unit,
                wireWord(textures[unit]->descriptor,0xb0),wireWord(textures[unit]->descriptor,0xd4));
        }else {
            if(!loadTexture(o->parent,textures[unit]))return NotReady;
            f.textures[unit]=textures[unit]->resource.resource;
        }
    }
    if(!loadFramebufferResolved(o->parent,target,attachment,depth,stencil))return NotReady;
    f.target=target->resource.resource;
    if(f.depthStencil.depthTest)f.depth=depth->resource.resource;
    if(f.depthStencil.stencilTest)f.stencil=stencil->resource.resource;
    profile.mark(); // Image import/residency.
    TegraGLDTransport::Session session={o->parent->connection,o->connection,0};Receipt pending={};
    const bool mergeSourceOver=blend==TegraGLDRaster::PremultipliedSourceOver && colorMask==15 && !opaqueTarget;
    uint32_t result=completion?collectNativeProgram(o,f,programSlot,programGeneration,program.attributeMask,mergeSourceOver):
        TegraGLDTransport::submitCheckedProgram(&session,f,program,&pending);
    profile.mark(); // Transport, including the kernel round trip.
    if(result)traceFailure("program transport",result,f.flags,f.textureMask,f.width,f.height);
    if(result==TegraRender::Success) {
        markFramebufferResolved(o->parent,target,depth,stencil);
        o->quadPending=true;
        if(!completion){o->quadFence=pending.fence;receipt=pending;}
    }else if(result!=BadArgument && result!=NoMemory && result!=NotReady && result!=Busy) {
        markFramebufferResolved(o->parent,target,depth,stencil);o->quadUncertain=true;
    }
    profile.mark(); // CPU image aliases and receipt bookkeeping.
    return result;
}
uint32_t submitProgramQuad(void *context,const ProgramQuad &q,TegraRender::Receipt &receipt,
                          const TegraGLDShader::Runtime *runtime) {
    Lock lock;return submitProgramDraw(lookup(context,ContextKind),q,receipt,runtime);
}
uint32_t submitCurrentProgramQuad(void *context,const ProgramQuad &q,TegraRender::Receipt &receipt,
                                 const TegraGLDShader::Runtime *runtime) {
    Lock lock;Object *o=lookup(context,ContextKind);
    if(!o || q.vertexPipeline || q.fragmentPipeline || q.vertexVectors || q.vertexBytes ||
       q.fragmentVectors || q.fragmentBytes)return TegraRender::BadArgument;
    if(!accepting() || o->quadUncertain || o->parent->resourcesUncertain)return TegraRender::NotReady;
    if(o->quadPending || o->finishing)return TegraRender::Busy;
    ProgramQuad resolved=q;
    if(!currentProgram(o,resolved))return TegraRender::BadArgument;
    return submitProgramDraw(o,resolved,receipt,runtime);
}
uint32_t submitBoundProgramQuad(void *context,const ProgramQuad &q,TegraRender::Receipt &receipt,
                               const TegraGLDShader::Runtime *runtime) {
    Lock lock;Object *o=lookup(context,ContextKind);
    if(!o || q.vertexPipeline || q.fragmentPipeline || q.vertexVectors || q.vertexBytes ||
       q.fragmentVectors || q.fragmentBytes || q.linearMask)return TegraRender::BadArgument;
    for(unsigned unit=0;unit<16;++unit)if(q.textures[unit])return TegraRender::BadArgument;
    if(!accepting() || o->quadUncertain || o->parent->resourcesUncertain)return TegraRender::NotReady;
    if(o->quadPending || o->finishing)return TegraRender::Busy;
    ProgramQuad resolved=q;
    if(!currentProgram(o,resolved))return TegraRender::BadArgument;
    return submitProgramDraw(o,resolved,receipt,runtime,true);
}
static uint32_t submitRasterDraw(Object *o,const ProgramQuad &q,TegraRender::Receipt &receipt,
                                bool &submitted,const TegraGLDShader::Runtime *runtime,Lock *completion=0) {
    uint32_t primitive=0;
    if(!o || q.vertexPipeline || q.fragmentPipeline || q.vertexVectors || q.vertexBytes ||
       q.fragmentVectors || q.fragmentBytes || q.linearMask || (q.primitiveFlags!=0x8002 && q.primitiveFlags!=2) ||
       !TegraRender::encodeProgramPrimitive(q.primitiveMode,q.vertexCount,primitive) || !q.descriptor || !q.packed)
        return traceFailure("raster envelope",TegraRender::BadArgument,q.primitiveFlags,q.primitiveMode,q.vertexCount);
    for(unsigned unit=0;unit<16;++unit)if(q.textures[unit])return traceFailure("raster explicit texture",TegraRender::BadArgument,unit);
    for(unsigned axis=0;axis<4;++axis)if(q.scissor[axis])return traceFailure("raster explicit scissor",TegraRender::BadArgument,axis,q.scissor[axis]);
    if(!accepting() || o->quadUncertain || o->parent->resourcesUncertain)return traceFailure("raster uncertain",TegraRender::NotReady);
    if((o->quadPending && !completion) || o->finishing)return traceFailure("raster pending",TegraRender::Busy);
    uint32_t handle=wireWord(o->privateState,0x1c0);
    TegraGLDImage::Candidate target;
    Object *depth=0,*stencil=0;
    if(!framebufferTexture(o->parent,lookupWire(handle,FramebufferKind),&target,&depth,&stencil))
        return traceFailure("raster target",TegraRender::BadArgument,handle);
    ProgramQuad resolved=q;
    if(!currentProgram(o,resolved))return traceFailure("raster current program",TegraRender::BadArgument);
    TegraGLDRaster::State raster;
    const uint32_t attachments=(depth?TegraGLDRaster::HasDepth:0U)|(stencil?TegraGLDRaster::HasStencil:0U);
    TegraGLDRaster::Status status=TegraGLDRaster::decode(o->common,TegraGLDRaster::CommonBytes,target.width,target.height,raster,attachments);
    if(status==TegraGLDRaster::Empty){submitted=false;return TegraRender::Success;}
    if(status!=TegraGLDRaster::Ready)return traceFailure("raster state",TegraRender::BadArgument,status);
    memcpy(resolved.scissor,raster.clip,sizeof(raster.clip));
    uint32_t result=submitProgramDraw(o,resolved,receipt,runtime,true,
        raster.blend,raster.dither!=0,raster.viewport,raster.colorMask,raster.facing,&raster.generic,raster.depthRange,&raster.depthStencil,raster.polygonOffset,completion);
    if(result==TegraRender::Success)submitted=true;
    else traceFailure("raster program",result,raster.blend,raster.colorMask,raster.facing);
    return result;
}
uint32_t submitRasterProgramQuad(void *context,const ProgramQuad &q,TegraRender::Receipt &receipt,
                                bool &submitted,const TegraGLDShader::Runtime *runtime) {
    Lock lock;return submitRasterDraw(lookup(context,ContextKind),q,receipt,submitted,runtime);
}
static bool samePackedDescriptor(const void *current,const uint8_t *snapshot,size_t bytes) {
    return TegraGLDVertexData::samePackedDescriptor(current,snapshot,bytes,&packedLayouts);
}
void *allocatePrimitiveVertices(void *context,int32_t mode,uint32_t *capacity) {
    Lock lock(true);Object *o=lookup(context,ContextKind);
    if(!o || !capacity)return 0;
    uint32_t requested=*capacity;
    // A new native begin replaces the CPU window; only +58 consumption is
    // one-shot. No GPU retains a pointer to this userspace staging window.
    o->nativeAllocated=true;o->nativeAccepted=false;
    o->nativeDescriptorBytes=o->nativeStride=0;
    // Return valid CPU storage for the native producer regardless of whether
    // its draw is supported. Rejection happens in +58, before any import/GPU
    // submission. No allocation failure can arise after GLEngine enters TCL.
    o->nativeMode=(uint32_t)mode;
    o->nativeCapacity=mode==4?6U:4U;
    *capacity=o->nativeCapacity;
    if((mode==4 || mode==5 || mode==6) && requested && accepting() &&
       !o->quadUncertain && !o->finishing && !o->parent->resourcesUncertain) {
        uint32_t address=wireWord(o->common,0x5df0);
        if(address && !(address&3) && address<=0xffffffffU-sizeof(o->nativeDescriptor)) {
            const void *descriptor=(const void *)(uintptr_t)address;
            uint32_t entries=wireWord(descriptor,0)&255U;
            size_t bytes=8+8*entries;TegraGLDVertexData::Layout layout;
            if(entries && entries<=16 &&
               packedLayouts.decode(descriptor,bytes,layout)==TegraGLDVertexData::Decoded &&
               layout.stride==wireHalf(o->common,0x5dbe)) {
                memcpy(o->nativeDescriptor,descriptor,bytes);
                o->nativeDescriptorBytes=(uint32_t)bytes;o->nativeStride=layout.stride;
                o->nativeAccepted=true;
                if(mode==4) {
                    const unsigned capacity=TegraRender::programListCapacity(layout.attributeMask);
                    if(capacity>o->nativeCapacity)o->nativeCapacity=capacity;
                }
                memset(o->nativeVertices,0,layout.stride*o->nativeCapacity);
            }
            // The first native array setter runs after Begin allocates its
            // window. An empty key is not a malformed existing key: defer its
            // validation until +58, only with our published compact format.
            if(!entries && o->nativeFormat[0])o->nativeAccepted=true;
        }
        else if(!address && o->nativeFormat[0])o->nativeAccepted=true;
    }
    *capacity=o->nativeCapacity;
    return o->nativeVertices;
}
uint32_t submitPrimitiveVertices(void *context,uint32_t flags,int32_t mode,uint32_t count) {
    Lock lock(true);Object *o=lookup(context,ContextKind);
    if(!o)return TegraRender::BadArgument;
    uint32_t result=TegraRender::BadArgument;
    bool valid=o->nativeAllocated && o->nativeAccepted;
    o->nativeAllocated=o->nativeAccepted=false; // exactly one consumer
    if(valid && (flags==0x8002 || flags==2) && (uint32_t)mode==o->nativeMode &&
       count && count<=o->nativeCapacity) {
        uint32_t address=wireWord(o->common,0x5df0);
        if(!o->nativeDescriptorBytes && address && !(address&3) &&
           address<=0xffffffffU-sizeof(o->nativeDescriptor)) {
            const void *descriptor=(const void *)(uintptr_t)address;
            uint32_t entries=wireWord(descriptor,0)&255U;size_t bytes=8+8*entries;
            TegraGLDVertexData::Layout layout;
            if(entries && entries<=16 &&
               packedLayouts.decode(descriptor,bytes,layout)==TegraGLDVertexData::Decoded &&
               layout.stride==wireHalf(o->common,0x5dbe) &&
               layout.stride==((o->nativeFormat[0]>>16)&255U)*4) {
                memcpy(o->nativeDescriptor,descriptor,bytes);
                o->nativeDescriptorBytes=(uint32_t)bytes;o->nativeStride=layout.stride;
            }
        }
        uintptr_t vertices=(uintptr_t)o->nativeVertices;
        if(o->nativeDescriptorBytes && address && !(address&3) && address<=0xffffffffU-o->nativeDescriptorBytes &&
           o->nativeStride<=256 && o->nativeStride*count<=NativePrimitivePackedBytes &&
           vertices<=0xffffffffU-o->nativeStride*o->nativeCapacity &&
           wireHalf(o->common,0x5db8)==o->nativeStride &&
           wireWord(o->common,0x5d88)==vertices &&
           wireWord(o->common,0x5d74)==vertices+o->nativeStride*count &&
           wireWord(o->common,0x5d78)==vertices+o->nativeStride*o->nativeCapacity &&
           samePackedDescriptor((const void *)(uintptr_t)address,o->nativeDescriptor,o->nativeDescriptorBytes)) {
            // Fewer than three vertices produce no triangle. Preserve any
            // previously accepted job, with no imports or completion query.
            if(count<3)return TegraRender::Success;
            // A native Begin must always receive writable CPU storage, even
            // while a finish is blocked. Keep this draw's accepted bytes on
            // our stack before releasing the mutex, so a later/reentrant Begin
            // cannot overwrite either its descriptor or its packed vertices.
            uint8_t descriptor[136],packed[NativePrimitivePackedBytes],strip[4*256];
            ProgramQuad q={};q.descriptor=descriptor;q.descriptorBytes=o->nativeDescriptorBytes;
            q.packed=packed;q.packedBytes=o->nativeStride*count;
            memcpy(descriptor,(const void *)(uintptr_t)address,q.descriptorBytes);
            memcpy(packed,o->nativeVertices,q.packedBytes);
            q.primitiveFlags=flags;q.primitiveMode=(uint32_t)mode;q.vertexCount=count;
            unsigned draws=1;
            if(mode==4) {
                // Native list windows end on a triangle boundary. Ignore an
                // incomplete final triangle just as GL_TRIANGLES requires.
                q.vertexCount=count/3*3;q.packedBytes=o->nativeStride*q.vertexCount;
                TegraGLDVertexData::Layout layout;
                const bool decoded=packedLayouts.decode(descriptor,q.descriptorBytes,layout)==TegraGLDVertexData::Decoded;
                if(count==6 && decoded &&
                   TegraGLDVertexData::trianglePairToStrip(layout,packed,o->nativeStride*6,strip,o->nativeStride*4)) {
                    q.packed=strip;q.packedBytes=o->nativeStride*4;q.vertexCount=4;q.primitiveMode=5;
                }else if(q.vertexCount>3 && (!decoded || q.vertexCount>TegraRender::programListCapacity(layout.attributeMask))) {
                    draws=q.vertexCount/3;q.vertexCount=3;q.packedBytes=o->nativeStride*3;
                }
            }
            TegraRender::Receipt receipt;bool submitted=false;
            if(!accepting() || o->quadUncertain || o->parent->resourcesUncertain)result=TegraRender::NotReady;
            else if(o->finishing)result=TegraRender::Busy;
            else {
                // Collect complete owned frames in the bounded native batch.
                // Busy never accepts this primitive; flush/wait the previous
                // prefix and resolve the current associations again on retry.
                for(unsigned draw=0;draw<draws;++draw) {
                    submitted=false;
                    if(draw)q.packed=packed+draw*q.packedBytes;
                    result=submitRasterDraw(o,q,receipt,submitted,0,&lock);
                    // Busy means no job was accepted. A different process may
                    // own the global GR3D slot; wait and resolve all associations
                    // again. An accepted primitive is never replayed.
                    while(result==TegraRender::Busy && !submitted) {
                        result=o->quadPending?waitContextLocked(o,lock):waitAdmissionLocked(o,lock);
                        // A failed completion wait must retain the prior job.
                        // Only Busy from an unaccepted draw permits a retry.
                        if(result!=TegraRender::Success)break;
                        result=submitRasterDraw(o,q,receipt,submitted,0,&lock);
                    }
                    if(result!=TegraRender::Success)break;
                }
            }
        }
    }
    if(result!=TegraRender::Success) {
        traceFailure("primitive",result,flags,(uint32_t)mode,count,valid);
        traceFailure("primitive packing",result,o->nativeDescriptorBytes,o->nativeStride,o->nativeCapacity,o->nativeFormat[0]);
        if(!o->driverError)o->driverError=result==TegraRender::NoMemory?0x505:0x502;
    }
    return result;
}
uint32_t getError(void *context) {
    Lock lock(true);Object *o=lookup(context,ContextKind);
    if(!o)return 0x502; // never inspect a foreign or destroyed handle
    // Current ARMv7 Mercury fallback drains context before shared errors.
    // GLEngine drains its own latch before invoking this GLD entry.
    if(!o->driverError)o=o->parent;
    uint32_t error=o->driverError;o->driverError=0;
    if(error)traceFailure("GL error",error);
    return error;
}
static uint32_t clearFramebufferAttachments(Object *o,uint32_t mask,Lock &lock,
                                          const TegraGLDRaster::ExplicitClear *explicitValues=0) {
    using namespace TegraRender;
    if(!(mask&0x500U))return Success;
    uint32_t handle=wireWord(o->privateState,0x1c0);
    Object *target=lookupWire(handle,FramebufferKind),*color=framebufferTexture(o->parent,target),*depth=0,*stencil=0;
    TegraGLDImage::Candidate geometry;
    if(!color || !candidate(color,geometry) || !framebufferAttachments(o->parent,target,geometry,depth,stencil))return BadArgument;
    if(!(mask&0x100U))depth=0;if(!(mask&0x400U))stencil=0;
    if(!depth && !stencil)return Success;
    TegraGLDRaster::AttachmentClear values;
    const uint32_t present=(depth?TegraGLDRaster::HasDepth:0U)|(stencil?TegraGLDRaster::HasStencil:0U);
    if(!TegraGLDRaster::decodeAttachmentClear(o->common,TegraGLDRaster::CommonBytes,values,present,explicitValues))return BadArgument;
    uint32_t rectangle[4];TegraGLDRaster::Status clipped=TegraGLDRaster::decodeScissor(o->common,
        TegraGLDRaster::CommonBytes,geometry.width,geometry.height,rectangle);
    if(clipped==TegraGLDRaster::Empty || ((!depth || !values.depthMask) && (!stencil || !values.stencilMask)))return Success;
    if(clipped!=TegraGLDRaster::Ready)return BadArgument;
    TegraGLDImage::Attachment prior[2]={};Object *attachments[2]={depth,stencil};
    for(unsigned i=0;i<2;++i)if(attachments[i] &&
        !TegraGLDImage::decodeAttachment(attachments[i]->descriptor,TegraGLDImage::CpuDescriptorBytes,prior[i]))return BadArgument;
    Object *guarded[6]={o,o->parent,target,color,depth,stencil};
    for(unsigned i=0;i<6;++i)if(guarded[i] && guarded[i]->children==~0U)return NoMemory;
    for(unsigned i=0;i<6;++i)if(guarded[i])++guarded[i]->children;
    int waited=waitShareLocked(o->parent,lock);
    for(unsigned i=0;i<6;++i)if(guarded[i])--guarded[i]->children;
    if(waited || !accepting() || o->quadUncertain || o->parent->resourcesUncertain)return NotReady;
    if(wireWord(o->privateState,0x1c0)!=handle || framebufferTexture(o->parent,target)!=color)return BadArgument;
    Object *currentDepth=0,*currentStencil=0;TegraGLDImage::Candidate currentGeometry;
    if(!candidate(color,currentGeometry) || memcmp(&currentGeometry,&geometry,sizeof(geometry)) ||
       !framebufferAttachments(o->parent,target,currentGeometry,currentDepth,currentStencil) ||
       (depth && currentDepth!=depth) || (stencil && currentStencil!=stencil))return BadArgument;
    for(unsigned i=0;i<2;++i)if(attachments[i]) {
        TegraGLDImage::Attachment current;
        if(!TegraGLDImage::decodeAttachment(attachments[i]->descriptor,TegraGLDImage::CpuDescriptorBytes,current) ||
           memcmp(&current,&prior[i],sizeof(current)))return BadArgument;
    }
    for(unsigned i=0;i<2;++i)if(attachments[i] && !loadAttachment(o->parent,attachments[i]))return NotReady;
    for(unsigned i=0;i<2;++i)if(attachments[i]) {
        TegraAttachment::Clear request={TegraAttachment::Version,0,attachments[i]->resource.resource,
            rectangle[0],rectangle[1],rectangle[2],rectangle[3],
            i?values.stencilValue:values.depthValue,i?values.stencilMask:values.depthMask};
        uint32_t result=TegraGLDTransport::clearAttachment(o->parent->connection,request);
        if(result) {
            if(result!=BadArgument && result!=NoMemory && result!=Busy && result!=Pending && result!=NotReady)
                o->parent->resourcesUncertain=true;
            return result;
        }
        if(request.mask)attachments[i]->gpuWritten=true; // private backing owns the only current data
    }
    return Success;
}
static uint32_t clearFramebufferDraw(Object *o,uint32_t mask,Lock &lock,
                                    const TegraGLDRaster::ExplicitClear *explicitValues=0) {
    using namespace TegraRender;
    if(mask&~0x4500U)return BadArgument;
    if(!accepting() || o->quadUncertain || o->parent->resourcesUncertain)return NotReady;
    if(o->finishing)return Busy;
    if(!o->privateState)return BadArgument;
    uint32_t handle=wireWord(o->privateState,0x1c0);
    Object *target=lookupWire(handle,FramebufferKind),*attachment=framebufferTexture(o->parent,target);
    TegraGLDImage::Candidate prior;
    if(!attachment || !candidate(attachment,prior))return BadArgument;
    if(!(mask&0x4000U))return clearFramebufferAttachments(o,mask,lock,explicitValues);
    TegraGLDRaster::ClearState state;
    TegraGLDRaster::Status decoded=TegraGLDRaster::decodeClear(o->common,TegraGLDRaster::CommonBytes,
        prior.width,prior.height,state,explicitValues);
    if(decoded==TegraGLDRaster::Empty)return clearFramebufferAttachments(o,mask,lock,explicitValues);
    if(decoded!=TegraGLDRaster::Ready)return BadArgument;
    uint32_t cleared=clearFramebufferAttachments(o,mask,lock,explicitValues);if(cleared)return cleared;
    // Snapshot clear color/clip before unlocked completion I/O. Resolve the
    // framebuffer again afterwards; no registered object pointer crosses I/O.
    if(o->quadPending) {
        uint32_t result=waitContextLocked(o,lock);if(result)return result;
        if(!accepting() || o->quadUncertain || o->parent->resourcesUncertain)return NotReady;
    }
    if(wireWord(o->privateState,0x1c0)!=handle)return BadArgument;
    target=lookupWire(handle,FramebufferKind);attachment=framebufferTexture(o->parent,target);
    TegraGLDImage::Candidate current;
    if(!attachment || !candidate(attachment,current) || current.id!=prior.id ||
       current.kind!=prior.kind || current.width!=prior.width || current.height!=prior.height)return BadArgument;
    OwnedProgramFrame owned;if(!owned.frame)return NoMemory;
    ProgramFrame &f=*owned.frame;f.version=Version;f.flags=state.dither?ProgramDither:0;f.target=0x8000000100000001ULL;
    f.x=state.clip[0];f.y=state.clip[1];f.width=state.clip[2];f.height=state.clip[3];
    TegraGLDShader::initializeClearPrograms(f.vertex,f.fragment);
    if(TegraGLDFragment::colorMask(f.fragment.code.fragment,state.colorMask)!=TegraGLDFragment::Compiled)return BadArgument;
    if(opaqueTexture(attachment)) {
        if(TegraGLDFragment::opaqueAlpha(f.fragment.code.fragment)!=TegraGLDFragment::Compiled)return BadArgument;
        f.flags&=~ProgramDither;
    }
    // Positive values below FP20's normal range are far below one RGBA8
    // quantization step. Canonicalize them to zero, as with negative zero.
    for(unsigned lane=0;lane<4;++lane)if(state.color[lane]<uint32_t(97U<<23))state.color[lane]=0;
    if(TegraGLDShader::bindUniforms(f.vertex,0,0,f.vertexUniforms)!=TegraGLDShader::Compiled ||
       TegraGLDShader::bindUniforms(f.fragment,state.color,sizeof(state.color),f.fragmentUniforms)!=TegraGLDShader::Compiled)return BadArgument;
    const uint32_t positions[4][4]={{0xbf800000,0xbf800000,0,0x3f800000},
        {0x3f800000,0xbf800000,0,0x3f800000},{0xbf800000,0x3f800000,0,0x3f800000},
        {0x3f800000,0x3f800000,0,0x3f800000}};
    memcpy(f.attributes[0],positions,sizeof(positions));
    TegraGPUProgram::Layout layout;if(validateProgramFrame(f,layout)!=TegraRender::Success)return BadArgument;
    if(!loadFramebuffer(o->parent,target))return NotReady;
    f.target=target->resource.resource;
    TegraGLDTransport::Session session={o->parent->connection,o->connection,0};Receipt pending={};
    uint32_t result;
    for(;;) {
        result=TegraGLDTransport::submitCheckedProgram(&session,f,layout,&pending);
        if(result!=Busy)break;
        result=waitAdmissionLocked(o,lock);if(result)return result;
        // Color, clip and vertices remain owned snapshots. Re-resolve the
        // framebuffer after the unlocked wait; no resource pointer survives it.
        if(wireWord(o->privateState,0x1c0)!=handle)return BadArgument;
        target=lookupWire(handle,FramebufferKind);attachment=framebufferTexture(o->parent,target);
        if(!attachment || !candidate(attachment,current) || current.id!=prior.id || current.kind!=prior.kind ||
           current.width!=prior.width || current.height!=prior.height)return BadArgument;
        if(!loadFramebuffer(o->parent,target))return NotReady;
        f.target=target->resource.resource;
    }
    if(result==TegraRender::Success){markFramebufferWritten(o->parent,target);o->quadPending=true;o->quadFence=pending.fence;}
    else if(result!=BadArgument && result!=NoMemory && result!=NotReady && result!=Busy) {
        markFramebufferWritten(o->parent,target);o->quadUncertain=true;
    }
    return result;
}
void clearFramebuffer(void *context,uint32_t mask) {
    Lock lock;Object *o=lookup(context,ContextKind);if(!o)return;
    uint32_t result=clearFramebufferDraw(o,mask,lock);
    if(result!=TegraRender::Success && !o->driverError)o->driverError=result==TegraRender::NoMemory?0x505:0x502;
}
void clearFramebufferData(void *context,uint32_t buffers,const uint32_t *values) {
    Lock lock;Object *o=lookup(context,ContextKind);if(!o)return;
    if(!o->privateState){if(!o->driverError)o->driverError=0x502;return;}
    uint32_t result=TegraRender::BadArgument;
    TegraGLDRaster::ExplicitClear snapshot;
    if(TegraGLDRaster::decodeClearValues(values,TegraGLDRaster::NativeClearBytes,buffers,snapshot)) {
        const uint32_t mask=((buffers&TegraGLDRaster::NativeClearColor0)?0x4000U:0U)|
            ((buffers&TegraGLDRaster::NativeClearDepth)?0x100U:0U)|
            ((buffers&TegraGLDRaster::NativeClearStencil)?0x400U:0U);
        result=clearFramebufferDraw(o,mask,lock,&snapshot);
    }
    if(result!=TegraRender::Success && !o->driverError)o->driverError=result==TegraRender::NoMemory?0x505:0x502;
}
int initialize(const uint32_t *services,const uint8_t *grouped,uint32_t mask,
               void *opaque0,void *opaque1,uint32_t flags) {
    Lock lock;
    if(library.active)return BadState;
    if(!services || !grouped)return BadAddress;
    // Nexus7 has one GPU. Do not merge unrelated services or manufacture a
    // multi-renderer device. The selected bit need not be bit zero.
    if(!mask || (mask&(mask-1)))return BadDisplay;
    unsigned slot=0;while(!(mask&(1U<<slot)))++slot;
    if(grouped[slot] || !services[slot])return BadDisplay;
    TegraGLDTransport::Device pending={};uint64_t config[5]={};
    if(!TegraGLDTransport::openService(services[slot],&pending))return BadCodeModule;
    if(TegraGLDTransport::configuration(&pending,config) || config[0]!=0x30 || config[1]!=1 ||
       config[4]>0xffffffffULL || !deviceInfo(pending.info)) {
        TegraGLDTransport::close(&pending);return BadCodeModule;
    }
    library.transport=pending;memcpy(library.config,config,sizeof(config));
    library.opaque[0]=opaque0;library.opaque[1]=opaque1;
    library.mask=mask;library.flags=flags;library.active=true;return Success;
}
void terminate() {
    Lock lock;
    if(!library.active)return;
    // Library unload must not invalidate live share/program objects. Refuse
    // new objects, let existing owners destroy theirs, then close the device.
    library.terminating=true;finishTermination();
}
int version(uint32_t *major,uint32_t *minor,uint32_t *compat,uint32_t *family) {
    Lock lock;
    if(!accepting() || !major || !minor || !compat || !family)return 0;
    *major=ABIMajor;*minor=ABIMinor;*compat=ABICompat;*family=RendererFamily;return 1;
}
int createDevice(void **output,uint32_t mask,void *state) {
    Lock lock;
    if(!output || !state)return BadAddress;
    if(!accepting())return BadCodeModule;
    if(!mask || (mask&~library.mask))return BadDisplay;
    Object *o=allocate(DeviceKind,0,state);if(!o)return BadAlloc;
    // Native gpumCreateDevice writes config word4 and state bytes4/5. Keep
    // unknown bytes6/7 intact. SGX's extra byte7 store is not a Tegra feature.
    uint32_t config=(uint32_t)library.config[4];memcpy(state,&config,4);
    uint8_t *bytes=(uint8_t *)state;bytes[4]=bytes[5]=1;
    *output=o;return Success;
}
int destroyDevice(void *device) {
    Lock lock;Object *o=lookup(device,DeviceKind);
    if(!o)return BadValue;
    if(o->children)return BadState;
    dispose(o);return Success;
}
const char *deviceString(void *device,uint32_t selector) {
    Lock lock;
    if(!accepting() || !lookup(device,DeviceKind))return 0;
    switch(selector) {
    case 0x1f00:return "NVIDIA";
    case 0x1f01:return "NVIDIA Tegra 3";
    case 0x1f04:return "Tegra30GLDriver";
    // GLEngine translates GL_VERSION to 1f12/1f22 for ES1/ES2. Do not
    // advertise either API version or SGX extensions before full native
    // capability initialization and dispatch validation are implemented.
    default:return "";
    }
}
int populateRendererInfo(void *device,RendererInfo *output) {
    Lock lock;
    if(!output)return BadAddress;
    if(!accepting())return BadCodeModule;
    Object *o=lookup(device,DeviceKind);if(!o)return BadValue;
    const uintptr_t destination=(uintptr_t)output,maximum=~uintptr_t(0);
    if(destination>maximum-sizeof(*output))return BadAddress;
    // Keep a caller's invalid alias from corrupting the registered handle.
    const uintptr_t object=(uintptr_t)o;
    if(destination<object+sizeof(*o) && object<destination+sizeof(*output))return BadAddress;
    // Same fixed-format modes/policy as choosePixelFormat. Native Mercury's
    // SGX buffer/depth/stencil masks cannot describe this color-only backend.
    // Its output prefix matches the format node through stencilModes, but
    // RendererInfo's display mask is at 20, not Format's 30.
    RendererInfo info={};
    info.renderer=0x01020000U|RendererFamily;info.flags=0x500;
    info.colorModes=0x8000;info.accumModes=0x80000000U;
    info.depthModes=info.stencilModes=1;info.mask=library.mask;
    // Remaining sample/auxiliary/memory/feature fields stay zero. They do
    // not advertise SGX properties or an unimplemented GLES API version.
    memcpy(output,&info,sizeof(info));return Success;
}
int choosePixelFormat(void **output,const int32_t *attributes) {
    Lock lock;
    if(!output || !attributes)return BadAddress;
    if(!accepting())return BadCodeModule;
    TegraGLDPixelFormat::Format format={};bool matched=false;
    int result=TegraGLDPixelFormat::select(library.mask,
        0x01020000U|RendererFamily,attributes,format,matched);
    if(result)return result;
    if(!matched){*output=0;return Success;}
    Object *o=allocate(PixelFormatKind,0,0);if(!o)return BadAlloc;
    o->format=format;*output=&o->format;return Success;
}
int destroyPixelFormat(void *format) {
    Lock lock;
    for(Object *o=library.objects;o;o=o->next)if(o->kind==PixelFormatKind && &o->format==format) {
        if(o->children)return BadState;
        dispose(o);return Success;
    }
    return BadValue;
}
int createShared(void *device,void **output,void *state) {
    Lock lock;Object *parent=lookup(device,DeviceKind);
    if(!output)return BadAddress;
    if(!accepting())return BadCodeModule;
    if(!parent)return BadValue;
    uint32_t connection=0;
    if(!TegraGLDTransport::openShared(&library.transport,&connection))return BadCodeModule;
    Object *o=allocate(SharedKind,parent,state);
    if(!o){TegraGLDTransport::closeShared(&connection);return BadAlloc;}
    o->connection=connection;*output=o;return Success;
}
int destroyShared(void *shared) {
    Lock lock;Object *o=lookup(shared,SharedKind);
    if(!o)return BadValue;
    if(o->children)return BadState;
    TegraGLDTransport::closeShared(&o->connection);dispose(o);return Success;
}
int createContext(void *shared,void **output,const void *pixel,void *state,
                  void *common,void *privateState) {
    Lock lock;Object *parent=lookup(shared,SharedKind);
    if(!output || !pixel || !state || !common || !privateState)return BadAddress;
    if(!accepting())return BadCodeModule;
    if(!parent)return BadValue;
    TegraGLDPixelFormat::Format format;memcpy(&format,pixel,sizeof(format));
    if(!format.mask || (format.mask&~library.mask))return BadDisplay;
    // Only the format returned by our selector is implemented. Policy bits
    // 0/1 permit 0x501, 0x502 and 0x503; next is list metadata, not GPU state.
    if(format.renderer!=(0x01020000U|RendererFamily) ||
       (format.flags&~3U)!=0x500 || !(format.flags&3) ||
       format.bufferModes || format.colorModes!=0x8000 || format.accumModes!=0x80000000U ||
       format.depthModes!=1 || format.stencilModes!=1 || format.auxBuffers ||
       format.sampleModes || format.sampling || format.options)return BadValue;
    Object *o=allocate(ContextKind,parent,state);if(!o)return BadAlloc;
    o->nativeVertices=calloc(1,NativePrimitiveBytes);
    if(!o->nativeVertices){dispose(o);return BadAlloc;}
    if(!TegraGLDTransport::openContext(&library.transport,parent->connection,&o->connection)) {
        dispose(o);return BadCodeModule;
    }
    o->common=common;o->privateState=privateState;o->format=format;o->format.next=0;
    initializeContextLimits(state);
    *output=o;return Success;
}
int destroyContext(void *context) {
    Lock lock;Object *o=lookup(context,ContextKind);
    if(!o)return BadValue;
    if(o->finishing)return BadState;
    // Fences can outlive their producer context. Drain its captured writes
    // and detach completed fences before disposing the context identity.
    if(o->children && o->children==contextFenceBindings(o)) {
        if(waitContextLocked(o,lock)!=TegraRender::Success)return BadState;
    }
    if(o->children)return BadState;
    // Closing orphans the kernel queue. Its leases retain pinned resources
    // through drain or quarantine, independently of this userspace object.
    if(o->nativeFormat[0]) {
        uint32_t owned=(uint32_t)(uintptr_t)o->nativeFormat;
        for(unsigned offset=0x218;offset<=0x21c;offset+=4)
            if(wireWord(o->state,offset)==owned)
                capabilityWord((uint8_t *)o->state,offset,0);
    }
    TegraGLDTransport::closeContext(&o->connection);dispose(o);return Success;
}
uint32_t updateDispatch(void *context,void *dispatch,void *dirtyState) {
    Lock lock(true);Object *o=lookup(context,ContextKind);
    if(!o)return 0;
    // The current native common state starts at engine+810. GLEngine passes
    // its inline private callback table (engine+81fc) and dirty words (+520).
    // Do not follow an unregistered context or write through foreign output.
    uintptr_t common=(uintptr_t)o->common;
    if(!accepting() || !o->parent || !o->connection || o->finishing ||
       o->quadUncertain || o->parent->resourcesUncertain || common<0x810 ||
       (uintptr_t)dispatch!=common+0x79ec ||
       (uintptr_t)dirtyState!=common-0x2f0) {
        if(!o->driverError)o->driverError=0x502;
        return 0;
    }
    // SGX's return bit2 publishes compact format pointers at caps+218/+21c.
    // Without it native TCL reaches allocation with a zero packing stride.
    // Own the format in the context; GLE generates its array/immediate keys,
    // client conversions and stride from this verified F32 representation.
    ProgramQuad q;memset(&q,0,sizeof(q));
    if(currentProgram(o,q)) {
        // Dispatch needs the validated active vertex stage only. Share the
        // owned scratch pool with draws instead of allocating and copying
        // the maximum-size shader union at each native state update.
        OwnedProgramFrame scratch;
        if(!scratch.frame) {if(!o->driverError)o->driverError=0x505;return 0;}
        TegraGLDShader::Program &vp=scratch.frame->vertex;
        int result=compile((Object *)q.vertexPipeline,vp,0,true);
        bool valid=result==Success && vp.stage==0 &&
            TegraGLDVertexData::compactFormat(vp.code.vertex.attributeMask,o->nativeFormat);
        if(!valid) {if(!o->driverError)o->driverError=0x502;return 0;}
        uint32_t format=(uint32_t)(uintptr_t)o->nativeFormat;
        memcpy((uint8_t *)o->state+0x218,&format,4);
        memcpy((uint8_t *)o->state+0x21c,&format,4);
        return 7;
    }
    // No program/format (e.g. clear). Flag4 suppresses renderer fallback;
    // flag1 selects native TCL helpers. Submission checks support afresh.
    return 5;
}
uint32_t updateFramebuffer(void *context,uint32_t flags,bool draw) {
    Lock lock(true);Object *o=lookup(context,ContextKind);
    if(!o)return 0;
    (void)flags; // GLEngine filters dirty words; Tegra resamples the binding.
    if(!accepting() || !o->parent || !o->connection || !o->privateState ||
       o->finishing || o->quadUncertain || o->parent->resourcesUncertain) {
        if(!o->driverError)o->driverError=0x502;
        return 0;
    }
    Object *framebuffer=lookupWire(wireWord(o->privateState,draw?0x1c0:0x1c4),FramebufferKind);
    if(!framebuffer || framebuffer->parent!=o->parent || !loadFramebuffer(o->parent,framebuffer)) {
        if(!o->driverError)o->driverError=0x502;
        return 0;
    }
    // Original Mercury returns1 when the driver's internal dirty flags are
    // empty, or2 to request dispatch invalidation. Tegra has no deferred
    // native-state cache: every draw samples its program/raster again. Keep
    // pending jobs and immutable kernel leases independent of new FBO loads.
    return 1;
}
int createProgram(void *shared,void **output,uint32_t word0,uint32_t word1) {
    Lock lock;Object *parent=lookup(shared,SharedKind);
    if(!output)return BadAddress;
    if(!accepting())return BadCodeModule;
    if(!parent)return BadValue;
    Object *o=allocate(ProgramKind,parent,0);if(!o)return BadAlloc;
    o->words[0]=word0;o->words[1]=word1;*output=o;return Success;
}
int destroyProgram(void *shared,void *program) {
    Lock lock;Object *parent=lookup(shared,SharedKind),*o=lookup(program,ProgramKind);
    if(!parent || !o || o->parent!=parent)return BadValue;
    dispose(o);return Success;
}
int createPipeline(void *shared,void **output,const void *descriptor,void *state) {
    Lock lock;Object *parent=lookup(shared,SharedKind);
    if(!output)return BadAddress;
    if(!accepting())return BadCodeModule;
    if(!parent)return BadValue;
    Object *o=allocate(PipelineKind,parent,state);if(!o)return BadAlloc;
    registerDescriptor(o,descriptor);*output=o;return Success;
}
int destroyPipeline(void *shared,void *pipeline) {
    Lock lock;Object *parent=lookup(shared,SharedKind),*o=lookup(pipeline,PipelineKind);
    if(!parent || !o || o->parent!=parent)return BadValue;
    if(o->children)return BadState;
    dispose(o);return Success;
}
int compilePipeline(void *shared,void *pipeline,TegraGLDShader::Program &output,
                    const TegraGLDShader::Runtime *runtime) {
    Lock lock;Object *parent=lookup(shared,SharedKind),*o=lookup(pipeline,PipelineKind);
    if(!accepting())return BadCodeModule;
    if(!parent || !o || o->parent!=parent)return BadValue;
    return compile(o,output,runtime);
}
}
