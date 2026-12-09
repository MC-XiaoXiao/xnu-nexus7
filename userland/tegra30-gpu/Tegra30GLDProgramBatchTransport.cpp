/* SPDX-License-Identifier: BSD-2-Clause */
#include "Tegra30GLDTransport.h"
#include "Tegra30ProgramBatchWire.h"
#include "Tegra30ProgramCatalogWire.h"
#include "Tegra30ProgramCatalog.h"
#include <stdlib.h>
extern "C" int IOConnectCallStructMethod(uint32_t,unsigned int,const void *,size_t,void *,size_t *);
namespace TegraGLDTransport {
uint32_t registerProgramCode(const Session *session,const TegraRender::ProgramFrame &frame,uint64_t *out) {
    using namespace TegraRender;
    if(!session || !session->context || !session->shared || !out)return BadArgument;
    uint32_t packed[ProgramWireBytes/4];const size_t bytes=packActiveProgram(frame,packed);
    ProgramCodeReceipt reply={};size_t replyBytes=sizeof(reply);
    const uint32_t result=(uint32_t)IOConnectCallStructMethod(session->context,RegisterProgramSelector,
        bytes?(const void *)packed:&frame,bytes?bytes:sizeof(frame),&reply,&replyBytes);
    if(result)return result;
    if(replyBytes!=sizeof(reply) || reply.version!=Version || reply.reserved || !reply.code)return Error;
    *out=reply.code;return Success;
}
uint32_t submitPackedProgramBatch(const Session *session,const void *wire,size_t bytes,
                                  TegraRender::Receipt *receipt) {
    using namespace TegraRender;
    if(!session || !session->context || !session->shared || !receipt || !wire || bytes<4)return BadArgument;
    uint32_t magic;memcpy(&magic,wire,4);ProgramBatchLayout layout;uint64_t codes[ProgramBatchDrawLimit];
    const bool registered=magic==ProgramCatalogMagic;
    if(registered?!decodeCatalogBatch(wire,bytes,layout,codes):!decodeProgramBatch(wire,bytes,layout))return BadArgument;
    Receipt reply={};size_t replyBytes=sizeof(reply);
    const uint32_t result=(uint32_t)IOConnectCallStructMethod(session->context,
        registered?EnqueueRegisteredBatchSelector:EnqueueProgramBatchSelector,
        wire,bytes,&reply,&replyBytes);
    if(result)return result;
    if(replyBytes!=sizeof(reply) || reply.version!=Version)return Error;
    *receipt=reply;return Success;
}
static uint32_t submitBatch(const Session *session,const TegraRender::ProgramFrame *const *frames,
    const TegraGPUProgram::Layout *layouts,uint32_t count,TegraRender::Receipt *receipt,void *wire,size_t capacity) {
    using namespace TegraRender;
    if(!session || !session->context || !session->shared || !receipt || !frames ||
       !count || count>ProgramBatchDrawLimit || !wire)return BadArgument;
    for(uint32_t i=0;i<count;++i) {
        if(!frames[i])return BadArgument;
        TegraGPUProgram::Layout checked;
        const uint32_t result=layouts?validateProgramFrameState(*frames[i],layouts[i]):validateProgramFrame(*frames[i],checked);
        if(result!=Success)return result;
    }
    const size_t bytes=packProgramBatch(frames,count,static_cast<uint32_t *>(wire),capacity);
    if(!bytes)return BadArgument;
    Receipt reply={};size_t replyBytes=sizeof(reply);
    const uint32_t result=(uint32_t)IOConnectCallStructMethod(session->context,SubmitProgramBatchSelector,
        wire,bytes,&reply,&replyBytes);
    if(result)return result;
    if(replyBytes!=sizeof(reply) || reply.version!=Version)return Error;
    *receipt=reply;return Success;
}
uint32_t submitCheckedProgramBatch(const Session *session,const TegraRender::ProgramFrame *const *frames,
    const TegraGPUProgram::Layout *layouts,uint32_t count,TegraRender::Receipt *receipt,void *workspace,size_t capacity) {
    if(!layouts)return TegraRender::BadArgument;
    return submitBatch(session,frames,layouts,count,receipt,workspace,capacity);
}
uint32_t submitProgramBatch(const Session *session,const TegraRender::ProgramFrame *const *frames,
                            uint32_t count,TegraRender::Receipt *receipt) {
    if(!session || !session->context || !session->shared || !frames || !receipt ||
       !count || count>TegraRender::ProgramBatchDrawLimit)return TegraRender::BadArgument;
    void *wire=malloc(TegraRender::ProgramBatchWireBytes);if(!wire)return TegraRender::NoMemory;
    const uint32_t result=submitBatch(session,frames,0,count,receipt,wire,TegraRender::ProgramBatchWireBytes);
    free(wire);return result;
}
}
