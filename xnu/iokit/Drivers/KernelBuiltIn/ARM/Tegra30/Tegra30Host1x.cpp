/* SPDX-License-Identifier: BSD-2-Clause
 * Register/opcode facts checked against Linux v6.1 host1x01 and Grate GR3D.
 * Independently implemented bounded single-job transport, not Linux CDMA.
 */
#include "Tegra30Host1x.h"
#include "Tegra30GR3D.h"
namespace TegraHost1x {
Channel::Channel() : syncpoint(0),lastCompleted(0),target(0),put(0),counterBias(0),
    bound(false),inFlight(false),poisoned(false) {
#if TEGRA30_PROFILE
    profileClock=0;for(unsigned i=0;i<3;++i)batchPhaseTicks[i]=0;
#endif
}
bool Channel::drained() const {
    return io.readChannel(io.context,DMAGet)==put &&
        (io.readChannel(io.context,FIFOStatus)&FIFOEmpty)!=0;
}
Result Channel::fail() {
    io.writeChannel(io.context,DMAControl,Stop);io.barrier(io.context);
    poisoned=true;return Fault;
}
Result Channel::bind(const Operations &ops,const CommandStorage &buffer,uint32_t id) {
    if(bound)return Busy;
    if(!ops.readChannel || !ops.writeChannel || !ops.readSyncpoint ||
       !ops.publishCommands || !ops.barrier || !buffer.words ||
       (reinterpret_cast<uintptr_t>(buffer.words)&3) || !buffer.dma ||
       (buffer.dma&31) || buffer.bytes<32 || (buffer.bytes&31) ||
       buffer.bytes>0x100000 || buffer.dma>0xffffffffU-buffer.bytes ||
       id>=32 || id==DisplaySyncpoint)return Invalid;
    // Never reconfigure a running channel inherited from firmware/another
    // client. FIFO empty does not establish ownership; provider must own it.
    if(!(ops.readChannel(ops.context,DMAControl)&Stop) ||
       !(ops.readChannel(ops.context,FIFOStatus)&FIFOEmpty))return Busy;
    io=ops;storage=buffer;syncpoint=id;
    counterBias=0;lastCompleted=io.readSyncpoint(io.context,id);target=lastCompleted;
    bound=true;inFlight=false;poisoned=false;put=0;return Success;
}
Result Channel::submitFenceProbe(uint32_t *fence) {
    if(!bound || !fence)return Invalid;
    if(poisoned)return Fault;
    if(inFlight)return Busy;
    if(!(io.readChannel(io.context,DMAControl)&Stop) ||
       !(io.readChannel(io.context,FIFOStatus)&FIFOEmpty))return fail();
    if(observedCounter()!=lastCompleted)return fail();
    // SETCLASS(GR3D), NONINCR(INCR_SYNCPT,1), OP_DONE(id), NOP.
    // The NOP pads to two 64-bit channel fetches. DMA PUT/GET/END are byte
    // offsets relative to DMASTART on host1x01, not physical addresses.
    storage.words[0]=GR3DClass<<6;
    storage.words[1]=0x20000001U;
    storage.words[2]=(TegraGR3D::SyncpointOpDone<<8)|syncpoint;
    storage.words[3]=0x20000000U;
    return launch(16,fence);
}
Result Channel::launch(uint32_t bytes,uint32_t *fence,uint32_t increments) {
    if(!io.publishCommands(io.context,storage.words,bytes))return Fault;
    io.barrier(io.context);
    io.writeChannel(io.context,DMAStart,storage.dma);
    io.writeChannel(io.context,DMAPut,0);
    io.writeChannel(io.context,DMAEnd,storage.bytes);
    io.writeChannel(io.context,DMAControl,Stop|ResetGet|InitGet);
    io.barrier(io.context);
    put=bytes;target=lastCompleted+increments;inFlight=true;
    io.writeChannel(io.context,DMAPut,put);
    io.barrier(io.context);
    io.writeChannel(io.context,DMAControl,0);
    io.barrier(io.context);
    *fence=target;return Success;
}
Result Channel::submitCopyQuad(const TegraGR3D::CopyQuad &quad,uint32_t *fence) {
    if(!bound || !fence || !io.prepareCopyQuad)return Invalid;
    if(poisoned)return Fault;
    if(inFlight)return Busy;
    if(!(io.readChannel(io.context,DMAControl)&Stop) ||
       !(io.readChannel(io.context,FIFOStatus)&FIFOEmpty) ||
       observedCounter()!=lastCompleted)return fail();
    TegraGR3D::CommandBuffer commands;
    if(!TegraGR3D::buildCopyQuad(quad,commands,syncpoint))return Invalid;
    uint32_t count=commands.count,padded=count+(count&1U);
    if(padded*4>=storage.bytes)return Invalid;
    if(!io.prepareCopyQuad(io.context,quad))return Invalid;
    for(uint32_t i=0;i<count;++i)storage.words[i]=commands.words[i];
    if(count&1U)storage.words[count]=0x20000000U;
    return launch(padded*4,fence);
}
Result Channel::submitSourceOverQuad(const TegraGR3D::SourceOverQuad &quad,uint32_t *fence) {
    if(!bound || !fence || !io.prepareSourceOverQuad)return Invalid;
    if(poisoned)return Fault;
    if(inFlight)return Busy;
    if(!(io.readChannel(io.context,DMAControl)&Stop) ||
       !(io.readChannel(io.context,FIFOStatus)&FIFOEmpty) ||
       observedCounter()!=lastCompleted)return fail();
    TegraGR3D::CommandBuffer commands;
    if(!TegraGR3D::buildSourceOverQuad(quad,commands,syncpoint))return Invalid;
    uint32_t count=commands.count,padded=count+(count&1U);
    if(padded*4>=storage.bytes)return Invalid;
    if(!io.prepareSourceOverQuad(io.context,quad))return Invalid;
    for(uint32_t i=0;i<count;++i)storage.words[i]=commands.words[i];
    if(count&1U)storage.words[count]=0x20000000U;
    return launch(padded*4,fence);
}
Result Channel::submitCompositeQuad(const TegraGR3D::CompositeQuad &quad,uint32_t *fence) {
    if(!bound || !fence || !io.prepareSourceOverQuad)return Invalid;
    if(poisoned)return Fault;
    if(inFlight)return Busy;
    if(!(io.readChannel(io.context,DMAControl)&Stop) ||
       !(io.readChannel(io.context,FIFOStatus)&FIFOEmpty) ||
       observedCounter()!=lastCompleted)return fail();
    TegraGR3D::CommandBuffer commands;
    if(!TegraGR3D::buildCompositeQuad(quad,commands,syncpoint))return Invalid;
    uint32_t count=commands.count,padded=count+(count&1U);
    if(padded*4>=storage.bytes)return Invalid;
    if(!io.prepareSourceOverQuad(io.context,quad.image))return Invalid;
    for(uint32_t i=0;i<count;++i)storage.words[i]=commands.words[i];
    if(count&1U)storage.words[count]=0x20000000U;
    return launch(padded*4,fence);
}
Result Channel::submitClippedCopyQuad(const TegraGR3D::ClippedCopyQuad &quad,uint32_t *fence) {
    if(!bound || !fence || !io.prepareCopyQuad)return Invalid;
    if(poisoned)return Fault;
    if(inFlight)return Busy;
    if(!(io.readChannel(io.context,DMAControl)&Stop) ||
       !(io.readChannel(io.context,FIFOStatus)&FIFOEmpty) ||
       observedCounter()!=lastCompleted)return fail();
    TegraGR3D::CommandBuffer commands;
    if(!TegraGR3D::buildClippedCopyQuad(quad,commands,syncpoint))return Invalid;
    uint32_t count=commands.count,padded=count+(count&1U);
    if(padded*4>=storage.bytes)return Invalid;
    if(!io.prepareCopyQuad(io.context,quad.image))return Invalid;
    for(uint32_t i=0;i<count;++i)storage.words[i]=commands.words[i];
    if(count&1U)storage.words[count]=0x20000000U;
    return launch(padded*4,fence);
}
Result Channel::poll(uint32_t *completed) {
    if(!bound || !completed)return Invalid;
    if(poisoned)return Fault;
    uint32_t observed=observedCounter();
    if(!inFlight) {
        if(observed!=lastCompleted || !(io.readChannel(io.context,DMAControl)&Stop) ||
           !(io.readChannel(io.context,FIFOStatus)&FIFOEmpty))return fail();
        *completed=lastCompleted;return Success;
    }
    // A batch may have intermediate OP_DONE increments. Only its final
    // increment plus FIFO drain permits resource retirement. Unsigned deltas
    // handle wrap and reject every advance outside this owned interval.
    if(observed-lastCompleted<target-lastCompleted)return Pending;
    if(observed!=target)return fail();
    if(!drained())return Pending;
    io.writeChannel(io.context,DMAControl,Stop);io.barrier(io.context);
    // Recheck before allowing the storage to be reused/freed.
    if(!drained())return fail();
    lastCompleted=target;inFlight=false;*completed=lastCompleted;return Success;
}
Result Channel::timeout() {
    if(!bound)return Invalid;
    if(poisoned)return Fault;
    if(!inFlight)return Success;
    return fail();
}
uint32_t Channel::finish(uint32_t *completed) {
    if(!completed)return 0xe00002c2U; // BadArgument
    Result result=poll(completed);
    if(result==Success)return 0;
    if(result==Pending)return 0xe00002d6U; // Busy, retried by GPUSupport
    if(result==Fault)return 0xe00002bcU; // Error: completion is unproven
    return 0xe00002d8U; // NotReady, including an unbound channel
}
Result Channel::release() {
    if(!bound)return Invalid;
    if(poisoned)return Fault;
    if(inFlight)return Busy;
    if(!(io.readChannel(io.context,DMAControl)&Stop) ||
       !(io.readChannel(io.context,FIFOStatus)&FIFOEmpty))return fail();
    if(observedCounter()!=lastCompleted)return fail();
    bound=false;return Success;
}
}
