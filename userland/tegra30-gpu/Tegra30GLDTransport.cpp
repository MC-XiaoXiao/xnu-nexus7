/* SPDX-License-Identifier: BSD-2-Clause
 * Small Apple IOAcceleratorES transport used by the ARM32 GLD boundary.
 * The framework ABI is kept here; no Tegra command or user pointer crosses it.
 */
#include "Tegra30GLDTransport.h"
#include "Tegra30GraphicsRequest.h"
#include "Tegra30TextureLayout.h"
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
extern "C" {
typedef unsigned int mach_port_t;
typedef int kern_return_t;
void *IOServiceMatching(const char *name);
mach_port_t IOServiceGetMatchingService(mach_port_t master,void *matching);
kern_return_t IOServiceOpen(mach_port_t service,mach_port_t task,
                            unsigned int type,mach_port_t *connection);
kern_return_t IOServiceClose(mach_port_t connection);
kern_return_t IOConnectGetService(mach_port_t connection,mach_port_t *service);
kern_return_t IOConnectAddClient(mach_port_t context,mach_port_t shared);
kern_return_t IOObjectRelease(mach_port_t object);
kern_return_t IOConnectCallStructMethod(mach_port_t connection,unsigned int selector,
    const void *input,size_t inputSize,void *output,size_t *outputSize);
kern_return_t IOConnectCallScalarMethod(mach_port_t connection,unsigned int selector,
    const uint64_t *input,uint32_t inputCount,uint64_t *output,uint32_t *outputCount);
kern_return_t IOConnectCallMethod(mach_port_t connection,uint32_t selector,
    const uint64_t *scalarInput,uint32_t scalarInputCount,const void *structureInput,
    size_t structureInputSize,uint64_t *scalarOutput,uint32_t *scalarOutputCount,
    void *structureOutput,size_t *structureOutputSize);
kern_return_t IOConnectMapMemory(mach_port_t connection,uint32_t type,mach_port_t task,
    uint32_t *address,uint32_t *bytes,uint32_t options);
kern_return_t IOConnectUnmapMemory(mach_port_t connection,uint32_t type,mach_port_t task,uint32_t address);
extern mach_port_t mach_task_self_;
}
namespace TegraGLDTransport {
uint32_t allocateAttachment(uint32_t shared,const TegraAttachment::Allocate &request,TegraRender::ImageResource *out) {
    if(!shared || !out || !TegraAttachment::validate(request))return TegraRender::BadArgument;
    TegraRender::ImageResource reply={};size_t bytes=sizeof(reply);
    uint32_t result=(uint32_t)IOConnectCallStructMethod(shared,TegraAttachment::AllocateSelector,
        &request,sizeof(request),&reply,&bytes);
    if(result)return result;
    if(bytes!=sizeof(reply) || reply.version!=TegraRender::Version || reply.surface ||
       !TegraRender::imageResourceID(reply.resource) || !TegraAttachment::geometry(reply.geometry) ||
       reply.geometry.width!=request.width || reply.geometry.height!=request.height ||
       reply.geometry.format!=request.format)return TegraRender::Error;
    *out=reply;return TegraRender::Success;
}
uint32_t clearAttachment(uint32_t shared,const TegraAttachment::Clear &request) {
    if(!shared || !TegraAttachment::validate(request) || !TegraRender::imageResourceID(request.resource))return TegraRender::BadArgument;
    size_t bytes=0;
    return (uint32_t)IOConnectCallStructMethod(shared,TegraAttachment::ClearSelector,&request,sizeof(request),0,&bytes);
}
uint32_t importSurface(uint32_t shared,const TegraRender::ImportSurface &request,TegraRender::ImageResource *out) {
    if(!shared || !out || !TegraRender::validate(request))return TegraRender::BadArgument;
    TegraRender::ImageResource reply={};size_t bytes=sizeof(reply);
    uint32_t result=(uint32_t)IOConnectCallStructMethod(shared,TegraRender::ImportSurfaceSelector,
        &request,sizeof(request),&reply,&bytes);
    if(result)return result;
    if(bytes!=sizeof(reply) || reply.version!=TegraRender::Version || reply.surface!=request.surface ||
       !TegraRender::imageResourceID(reply.resource) || !TegraDisplay::geometry(reply.geometry) ||
       (reply.geometry.row&15) || ((request.roles&TegraRender::ImageTexture) &&
       reply.geometry.row!=TegraTexture::colorRow(reply.geometry.width,reply.geometry.elementBytes)))return TegraRender::Error;
    *out=reply;return TegraRender::Success;
}
uint32_t releaseImage(uint32_t shared,uint64_t resource) {
    if(!shared || !TegraRender::imageResourceID(resource))return TegraRender::BadArgument;
    return (uint32_t)IOConnectCallScalarMethod(shared,2,&resource,1,0,0);
}
uint32_t submitFrame(const Session *session,const TegraRender::ResourceFrame &frame,TegraRender::Receipt *receipt) {
    if(!session || !session->context || !session->shared || !receipt || !TegraRender::validate(frame))
        return TegraRender::BadArgument;
    TegraRender::Receipt reply={};size_t bytes=sizeof(reply);
    uint32_t result=(uint32_t)IOConnectCallStructMethod(session->context,TegraRender::SubmitResourceFrameSelector,
        &frame,sizeof(frame),&reply,&bytes);
    if(result)return result;
    if(bytes!=sizeof(reply) || reply.version!=TegraRender::Version)return TegraRender::Error;
    *receipt=reply;return TegraRender::Success;
}
uint32_t submitFrame(const Session *session,const TegraRender::Frame &frame,TegraRender::Receipt *receipt) {
    if(!session || !session->context || !session->shared || !receipt || !TegraRender::validate(frame))
        return TegraRender::BadArgument;
    TegraRender::Receipt temporary={};size_t bytes=sizeof(temporary);
    uint32_t result=(uint32_t)IOConnectCallStructMethod(session->context,TegraRender::SubmitFrameSelector,
        &frame,sizeof(frame),&temporary,&bytes);
    if(result)return result;
    // Fence zero is a valid wrap from 0xffffffff, not an absent fence.
    if(bytes!=sizeof(temporary) || temporary.version!=TegraRender::Version)return TegraRender::Error;
    *receipt=temporary;return TegraRender::Success;
}
uint32_t finish(const Session *session) {
    if(!session || !session->context || !session->shared)return 0xe00002c2U;
    return (uint32_t)IOConnectCallMethod(session->context,TegraGraphics::FinishSelector,
        0,0,0,0,0,0,0,0);
}
uint32_t surfaceBarrier(uint32_t shared) {
    if(!shared)return TegraRender::BadArgument;
    return (uint32_t)IOConnectCallMethod(shared,TegraRender::SurfaceBarrierSelector,
        0,0,0,0,0,0,0,0);
}
uint32_t signalGraphicsNotification(const Session *session,const TegraRender::GraphicsNotification &request) {
    if(!session || !session->context || !session->shared || !TegraRender::validate(request))
        return TegraRender::BadArgument;
    return (uint32_t)IOConnectCallStructMethod(session->context,TegraRender::SignalGraphicsNotificationSelector,
        &request,sizeof(request),0,0);
}
uint32_t submitQuad(const Session *session,const TegraRender::ImageQuad &quad,TegraRender::Receipt *receipt) {
    if(!session || !session->context || !session->shared || !receipt || !TegraRender::validate(quad))
        return TegraRender::BadArgument;
    TegraRender::Receipt reply={};size_t bytes=sizeof(reply);
    uint32_t result=(uint32_t)IOConnectCallStructMethod(session->context,TegraRender::SubmitImageQuadSelector,
        &quad,sizeof(quad),&reply,&bytes);
    if(result)return result;
    if(bytes!=sizeof(reply) || reply.version!=TegraRender::Version)return TegraRender::Error;
    *receipt=reply;return TegraRender::Success;
}
uint32_t submitComposite(const Session *session,const TegraRender::ImageComposite &quad,TegraRender::Receipt *receipt) {
    if(!session || !session->context || !session->shared || !receipt || !TegraRender::validate(quad))
        return TegraRender::BadArgument;
    TegraRender::Receipt reply={};size_t bytes=sizeof(reply);
    uint32_t result=(uint32_t)IOConnectCallStructMethod(session->context,TegraRender::SubmitImageCompositeSelector,
        &quad,sizeof(quad),&reply,&bytes);
    if(result)return result;
    if(bytes!=sizeof(reply) || reply.version!=TegraRender::Version)return TegraRender::Error;
    *receipt=reply;return TegraRender::Success;
}
int openSession(const Device *device,Session *session) {
    if(!device || !device->connection || !session || session->shared || session->context ||
       device->info.resourcePrivateBytes>TegraGraphics::MaxResourcePrivateBytes)return 0;
    mach_port_t service=0,shared=0,context=0;
    if(IOConnectGetService(device->connection,&service) || !service)return 0;
    kern_return_t result=IOServiceOpen(service,mach_task_self_,TegraGraphics::SharedType,&shared);
    if(!result && shared)result=IOServiceOpen(service,mach_task_self_,TegraGraphics::GLContextType,&context);
    IOObjectRelease(service);
    if(!result && shared && context)result=IOConnectAddClient(context,shared);
    if(result || !shared || !context) {
        if(context)IOServiceClose(context);
        if(shared)IOServiceClose(shared);
        return 0;
    }
    session->shared=shared;session->context=context;
    session->privateBytes=device->info.resourcePrivateBytes;return 1;
}
int openContext(const Device *device,uint32_t shared,uint32_t *connection) {
    if(!device || !device->connection || !shared || !connection || *connection ||
       device->info.resourcePrivateBytes>TegraGraphics::MaxResourcePrivateBytes)return 0;
    mach_port_t service=0,context=0;
    if(IOConnectGetService(device->connection,&service) || !service)return 0;
    kern_return_t result=IOServiceOpen(service,mach_task_self_,TegraGraphics::GLContextType,&context);
    IOObjectRelease(service);
    if(!result && context)result=IOConnectAddClient(context,shared);
    if(result || !context) {
        if(context)IOServiceClose(context);
        return 0;
    }
    *connection=context;return 1;
}
void closeContext(uint32_t *connection) {
    if(!connection)return;
    if(*connection)IOServiceClose(*connection);
    *connection=0;
}
void closeSession(Session *session) {
    if(!session)return;
    if(session->context)IOServiceClose(session->context);
    if(session->shared)IOServiceClose(session->shared);
    session->context=session->shared=session->privateBytes=0;
}
int unmapContextMemory(ContextMemory *memory) {
    if(!memory)return 0;
    bool good=true;
    for(int i=2;i>=0;--i)if(memory->address[i]) {
        if(!memory->connection || IOConnectUnmapMemory(memory->connection,i,mach_task_self_,memory->address[i]))good=false;
        else {memory->address[i]=0;memory->bytes[i]=0;}
    }
    if(good)memory->connection=0;
    return good?1:0;
}
int mapContextMemory(const Session *session,ContextMemory *memory) {
    if(!session || !session->context || !session->shared || !memory || memory->connection ||
       memory->address[0] || memory->address[1] || memory->address[2])return 0;
    ContextMemory pending={session->context,{0,0,0},{0,0,0}};
    bool good=true;
    for(unsigned i=0;i<3;++i) {
        if(IOConnectMapMemory(pending.connection,i,mach_task_self_,&pending.address[i],&pending.bytes[i],1) ||
           !pending.address[i] || (pending.address[i]&4095) || !pending.bytes[i] || (pending.bytes[i]&4095) ||
           pending.address[i]>=0x40000000U || pending.bytes[i]>0x40000000U-pending.address[i]){good=false;break;}
        for(unsigned j=0;j<i;++j)if(pending.address[i]<pending.address[j]+pending.bytes[j] &&
            pending.address[j]<pending.address[i]+pending.bytes[i])good=false;
        if(!good)break;
    }
    if(good){*memory=pending;return 1;}
    if(!unmapContextMemory(&pending))*memory=pending; // keep unreleased handles
    return 0;
}
int releaseResource(Session *session,uint64_t resourceID) {
    if(!session || !session->shared || !session->context || !resourceID)return 0;
    uint64_t input[1]={resourceID};
    return IOConnectCallScalarMethod(session->shared,2,input,1,0,0)==0;
}
int requestBuffer(Session *session,const TegraGraphics::RequestDataBuffer &request,
                  void *reply,size_t *replySize) {
    TegraGraphicsRequest::Validated validated;
    if(!session || !session->context || !session->shared || !reply || !replySize ||
       session->privateBytes>TegraGraphics::MaxResourcePrivateBytes ||
       !TegraGraphicsRequest::validate(request,validated))return 0;
    uint32_t capacity=TegraGraphics::DataBufferRecordBytes+session->privateBytes;
    if(*replySize<capacity)return 0;
    // Prefix is local validation space; selector3 returns record+private only.
    unsigned char *temporary=(unsigned char *)malloc(16+capacity);if(!temporary)return 0;
    memset(temporary,0,16);size_t actual=capacity;
    kern_return_t result=IOConnectCallStructMethod(session->context,TegraGraphics::RequestDataBufferSelector,
        &request,sizeof(request),temporary+16,&actual);
    bool ok=!result && actual==capacity &&
        TegraGraphicsRequest::validateReply(temporary,1,session->privateBytes,0x40000000U);
    TegraGraphics::DataBufferRecord record={};
    if(ok){memcpy(&record,temporary+16,sizeof(record));ok=record.dataBytes>=request.bytes;}
    if(ok){memcpy(reply,temporary+16,actual);*replySize=actual;}
    free(temporary);return ok?1:0;
}
int submit(Session *session,const TegraGraphics::SubmitRequest &request,
           void *reply,size_t *replySize) {
    uint32_t capacity=0;
    if(!session || !session->context || !session->shared || !reply || !replySize ||
       request.classCount>TegraGraphics::MaxDataBufferClasses ||
       !TegraGraphics::submitReplySize(request.classCount,session->privateBytes,capacity) ||
       *replySize<capacity)return 0;
    void *temporary=malloc(capacity);if(!temporary)return 0;
    size_t actual=capacity;
    kern_return_t result=IOConnectCallStructMethod(session->context,TegraGraphics::SubmitSelector,
        &request,sizeof(request),temporary,&actual);
    TegraGraphics::SubmitReplyHeader header={};uint32_t expected=0;
    if(!result && actual>=sizeof(header) && actual<=capacity)memcpy(&header,temporary,sizeof(header));
    bool ok=!result && actual>=sizeof(header) && actual<=capacity &&
        header.classCount==request.classCount &&
        TegraGraphics::submitReplySize(header.classCount,session->privateBytes,expected) && actual==expected &&
        TegraGraphicsRequest::validateReply(temporary,header.classCount,session->privateBytes,0x40000000U);
    if(ok){memcpy(reply,temporary,actual);*replySize=actual;}
    free(temporary);return ok?1:0;
}
uint32_t configuration(const Device *device,uint64_t output[5]) {
    if(!device || !device->connection || !output)return TegraRender::BadArgument;
    uint64_t values[5]={};uint32_t count=5;
    uint32_t result=(uint32_t)IOConnectCallScalarMethod(device->connection,
        TegraGraphics::DeviceConfigSelector,0,0,values,&count);
    if(result)return result;
    if(count!=5)return TegraRender::Error;
    memcpy(output,values,sizeof(values));return 0;
}
int openShared(const Device *device,uint32_t *connection) {
    if(!device || !device->connection || !connection || *connection)return 0;
    mach_port_t service=0,shared=0;
    if(IOConnectGetService(device->connection,&service) || !service)return 0;
    kern_return_t result=IOServiceOpen(service,mach_task_self_,TegraGraphics::SharedType,&shared);
    IOObjectRelease(service);
    if(result || !shared){if(shared)IOServiceClose(shared);return 0;}
    *connection=shared;return 1;
}
void closeShared(uint32_t *connection) {
    if(!connection)return;
    if(*connection)IOServiceClose(*connection);
    *connection=0;
}
int openService(uint32_t service,Device *device) {
    if(!service || !device || device->connection)return 0;
    mach_port_t connection=0;
    kern_return_t result=IOServiceOpen(service,mach_task_self_,TegraGraphics::DeviceType,&connection);
    if(result || !connection){if(connection)IOServiceClose(connection);return 0;}
    TegraGraphics::DeviceInfo info={};
    size_t outputSize=sizeof(info);
    result=IOConnectCallStructMethod(connection,TegraGraphics::DeviceInfoSelector,
        0,0,&info,&outputSize);
    if(result || outputSize!=sizeof(info)) {
        IOServiceClose(connection);return 0;
    }
    device->info=info;device->connection=connection;return 1;
}
int open(Device *device) {
    if(!device || device->connection)return 0;
    void *matching=IOServiceMatching("IOAcceleratorES");
    if(!matching)return 0;
    mach_port_t service=IOServiceGetMatchingService(0,matching);
    if(!service)return 0;
    int result=openService(service,device);IOObjectRelease(service);return result;
}
void close(Device *device) {
    if(!device)return;
    if(device->connection)IOServiceClose(device->connection);
    device->connection=0;
}
}
