/* SPDX-License-Identifier: BSD-2-Clause
 * Tegra30 register/opcode facts: Linux v6.1 hw_host1x01_uclass.h/opcodes.h.
 * Independently emitted bounded lists; no client-provided GPU commands.
 */
#include "Tegra30ProgramBatch.h"
#include "Tegra30Host1x.h"
#include "Tegra30GraphicsResources.h"
namespace TegraGR3D {
namespace {
bool range(const void *p,size_t bytes) {
    return p && reinterpret_cast<uintptr_t>(p)<=~uintptr_t(0)-bytes;
}
bool overlap(const void *a,size_t bytes,const void *b,size_t other) {
    if(!range(a,bytes) || !range(b,other))return true;
    const uintptr_t first=reinterpret_cast<uintptr_t>(a),second=reinterpret_cast<uintptr_t>(b);
    return first<second+other && second<first+bytes;
}
bool aliasesInputs(const ProgramBatchItem *items,uint32_t count,const void *out,size_t bytes) {
    if(overlap(items,count*sizeof(*items),out,bytes))return true;
    for(uint32_t i=0;i<count;++i) {
        const ProgramQuad &q=*items[i].quad;
        if(overlap(&q,sizeof(q),out,bytes) ||
           overlap(q.vertex,sizeof(*q.vertex),out,bytes) ||
           overlap(q.fragment,sizeof(*q.fragment),out,bytes) ||
           overlap(q.vertexUniforms,sizeof(*q.vertexUniforms),out,bytes) ||
           overlap(q.fragmentUniforms,sizeof(*q.fragmentUniforms),out,bytes) ||
           (items[i].compiled && overlap(items[i].compiled,sizeof(*items[i].compiled),out,bytes)))return true;
    }
    return false;
}
ProgramResult inspectBatch(const ProgramBatchItem *items,uint32_t count,uint32_t completed,
                           uint32_t syncpoint,ProgramBatchInfo &info,ProgramQuadEncoding *encodings=0) {
    if(!programBatchCounterRange(completed,count) || (count>1 &&
       (completed>0xffffffU || count-1>0xffffffU-completed)) || !range(items,count*sizeof(*items)) ||
       (reinterpret_cast<uintptr_t>(items)&(__alignof__(ProgramBatchItem)-1)))return InvalidProgramStorage;
    uint32_t words=2*(count-1);
    for(uint32_t i=0;i<count;++i) {
        if(!range(items[i].quad,sizeof(*items[i].quad)) ||
           (reinterpret_cast<uintptr_t>(items[i].quad)&(__alignof__(ProgramQuad)-1)))return InvalidProgramStorage;
        ProgramQuadEncoding local;
        ProgramQuadEncoding &draw=encodings?encodings[i]:local;
        ProgramResult result=draw.prepare(*items[i].quad,syncpoint,items[i].compiled);
        if(result!=ProgramReady)return result;
        words+=draw.wordCount();
    }
    ProgramBatchInfo checked={count,words+(words&1U)};info=checked;return ProgramReady;
}
}
bool programBatchCounterRange(uint32_t completed,uint32_t count) {
    // This guard checks logical receipts. Channel separately makes every
    // hardware wait representable before building or launching a batch.
    (void)completed;return count && count<=MaxProgramBatchDraws;
}
ProgramResult measureProgramBatch(const ProgramBatchItem *items,uint32_t count,uint32_t completed,
                                 uint32_t syncpoint,ProgramBatchInfo &output) {
    ProgramBatchInfo checked;
    ProgramResult result=inspectBatch(items,count,completed,syncpoint,checked);
    if(result!=ProgramReady)return result;
    if(aliasesInputs(items,count,&output,sizeof(output)))return InvalidProgramStorage;
    output=checked;return ProgramReady;
}
ProgramResult buildProgramBatch(const ProgramBatchItem *items,uint32_t count,uint32_t completed,
                               uint32_t syncpoint,uint32_t *words,size_t capacity,ProgramBatchInfo &output) {
    ProgramQuadEncoding encodings[MaxProgramBatchDraws];
    ProgramBatchInfo checked;
    ProgramResult result=inspectBatch(items,count,completed,syncpoint,checked,encodings);
    if(result!=ProgramReady)return result;
    if(!words || capacity<checked.wordCount)return ProgramNoSpace;
    const size_t bytes=checked.wordCount*4;
    if((reinterpret_cast<uintptr_t>(words)&3U) || aliasesInputs(items,count,words,bytes) ||
       aliasesInputs(items,count,&output,sizeof(output)) || overlap(words,bytes,&output,sizeof(output)))return InvalidProgramStorage;
    uint32_t at=0;
    for(uint32_t i=0;i<count;++i) {
        if(i) {
            // host1x01 WAIT_SYNCPT (method8), with the complete preceding
            // hardware threshold proven to fit24 bits. Client fence values
            // are independent and retain all32 bits through counterBias.
            words[at++]=0x00080041U;
            words[at++]=(syncpoint<<24)|(completed+i);
        }
        ProgramCommandInfo draw;
        result=encodings[i].emit(words+at,capacity-at,draw);
        if(result!=ProgramReady)return result;
        at+=draw.wordCount;
    }
    if(at&1U)words[at++]=0x20000000U;
    if(at!=checked.wordCount)return InvalidProgramStorage;
    output=checked;return ProgramReady;
}
}
namespace TegraGraphicsResources {
bool Table::beginProgramBatch(const TegraGR3D::ProgramBatchItem *items,uint32_t count,
                              const TegraGR3D::ProgramBatchInfo &info) {
    if(leased || !items || !count || count>TegraGR3D::MaxProgramBatchDraws || info.drawCount!=count)return false;
    uint32_t words=2*(count-1);
    for(uint32_t i=0;i<count;++i) {
        TegraGR3D::ProgramCommandInfo draw;
        if(!items[i].quad || TegraGR3D::measureProgramQuad(*items[i].quad,31,draw,items[i].compiled)!=TegraGR3D::ProgramReady ||
           !validateProgramResources(*items[i].quad,draw))return false;
        words+=draw.wordCount;
    }
    if(info.wordCount!=words+(words&1U))return false;
    leased=true;return true;
}
}
namespace TegraHost1x {
Result Channel::submitProgramBatch(const TegraGR3D::ProgramBatchItem *items,uint32_t count,
                                  const ProgramBatchPreparation &preparation,uint32_t *fence) {
    if(!bound || !fence || !preparation.prepare)return Invalid;
    if(poisoned)return Fault;if(inFlight)return Busy;
    if(!(io.readChannel(io.context,DMAControl)&Stop) || !(io.readChannel(io.context,FIFOStatus)&FIFOEmpty) ||
       observedCounter()!=lastCompleted)return fail();
    if(!count || count>TegraGR3D::MaxProgramBatchDraws)return Invalid;
    uint32_t hardwareCompleted=lastCompleted-counterBias;
    if(count>1 && (hardwareCompleted>0xffffffU || count-1>0xffffffU-hardwareCompleted)) {
        if(!io.rebaseSyncpoint)return Invalid;
        // No previous fetch, OP_DONE or resource access may survive this
        // boundary. Resetting the physical counter never advances a logical
        // receipt, and accepted CPU-only inputs still await their real draw.
        if(!drained() || !io.rebaseSyncpoint(io.context,syncpoint,hardwareCompleted) ||
           io.readSyncpoint(io.context,syncpoint))return fail();
        counterBias=lastCompleted;hardwareCompleted=0;
    }
#if TEGRA30_PROFILE
    uint64_t phaseBegin=profileClock?profileClock():0;
#endif
    TegraGR3D::ProgramBatchInfo info;
    if(TegraGR3D::buildProgramBatch(items,count,hardwareCompleted,syncpoint,storage.words,
        (storage.bytes-8)/4,info)!=TegraGR3D::ProgramReady)return Invalid;
#if TEGRA30_PROFILE
    if(profileClock){uint64_t now=profileClock();batchPhaseTicks[0]+=now-phaseBegin;phaseBegin=now;}
#endif
    if(!preparation.prepare(preparation.context,items,count,info))return Invalid;
#if TEGRA30_PROFILE
    if(profileClock){uint64_t now=profileClock();batchPhaseTicks[1]+=now-phaseBegin;phaseBegin=now;}
#endif
    const Result result=launch(info.wordCount*4,fence,count);
#if TEGRA30_PROFILE
    if(profileClock)batchPhaseTicks[2]+=profileClock()-phaseBegin;
#endif
    return result;
}
}
