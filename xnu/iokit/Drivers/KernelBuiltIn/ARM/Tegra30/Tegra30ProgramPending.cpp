/* SPDX-License-Identifier: BSD-2-Clause */
#include "Tegra30ProgramPending.h"
#include "Tegra30ProgramBatch.h"
#include "Tegra30ProgramBatchInput.h"
#include "Tegra30Surface.h"
#include <string.h>
namespace TegraRender {
ProgramPending::ProgramPending():pool(0),acceptedChannel(0),owner(0),count(0),leaseCount(0),base(0),failed(false),launched(false) {
    memset(leases,0,sizeof(leases));
}
bool ProgramPending::clear() {
    for(unsigned i=0;i<leaseCount;++i) {
        Lease &lease=leases[i];if(!lease.id)continue;
        if(lease.vote) {
            if(!TegraDisplay::releaseSurfaceGPUUse(lease.image->surfaceID,lease.image->descriptor))return false;
            lease.vote=false;
        }
        if(pool->retire(lease.id)!=Success)return false;
        lease.id=0;
    }
    for(unsigned i=0;i<count;++i)inputs[i].recycle();
    if(pool)pool->dropReference();pool=0;acceptedChannel=0;
    owner=count=leaseCount=base=0;failed=launched=false;return true;
}
uint32_t ProgramPending::appendProgram(uint32_t session,TegraSurfaceResources::Pool &resources,
    ProgramInput &input,TegraHost1x::Channel &channel,Receipt &reply,const Queue *predecessor) {
    if(!session || !input.get())return BadArgument;
    if(failed)return Error;
    if(count && (owner!=session || pool!=&resources || acceptedChannel!=&channel))return Busy;
    if(count==ProgramBatchDrawLimit)return Busy;
    uint32_t completed=base;
    if(!count) {
        if(predecessor && predecessor->active) {
            // Reserve receipts after this same context's submitted batch.
            // Only CPU snapshots/use leases are acquired here. Its command
            // and vertex DMA storage stays untouched until real retirement.
            if(predecessor->channel!=&channel || predecessor->owner!=session ||
               predecessor->resources!=&resources || !predecessor->submitted || predecessor->drained)return Busy;
            uint32_t observed=0;const TegraHost1x::Result state=channel.poll(&observed);
            if(state!=TegraHost1x::Pending && state!=TegraHost1x::Success)return NotReady;
            if(state==TegraHost1x::Success && observed!=predecessor->fence)return NotReady;
            completed=predecessor->fence;
        }else if(channel.poll(&completed)!=TegraHost1x::Success)return Busy;
    }
    if(!TegraGR3D::programBatchCounterRange(completed,count+1))return Busy;
    const ProgramFrame &frame=*input.get();
    // The exact owned input was already independently validated once.
    const TegraGPUProgram::Layout &layout=input.validatedLayout;
    uint64_t ids[19]={frame.target};uint32_t roles[19]={ImageTarget};unsigned total=1;
    for(unsigned slot=0;slot<16;++slot)if(layout.samplerMask&(1U<<slot)) {
        const unsigned unit=frame.fragmentUniforms.samplerUnits[slot];
        if(unit>=16)return BadArgument;
        const uint64_t id=frame.textures[unit];unsigned i=0;
        for(;i<total;++i)if(ids[i]==id){roles[i]|=ImageTexture;break;}
        if(i==total){ids[total]=id;roles[total++]=ImageTexture;}
    }
    if(frame.depthStencil.depthTest){ids[total]=frame.depth;roles[total++]=ImageDepth;}
    if(frame.depthStencil.stencilTest){ids[total]=frame.stencil;roles[total++]=ImageStencil;}
    // The command/import union is capped at64 distinct resources. Refuse
    // this unaccepted draw so the provider can flush the previous prefix.
    uint64_t unique[64];unsigned distinct=0;
    for(unsigned pass=0;pass<2;++pass)for(unsigned i=0;i<(pass?total:leaseCount);++i) {
        uint64_t id=pass?ids[i]:leases[i].id;unsigned at=0;
        for(;at<distinct && unique[at]!=id;++at){}
        if(at==distinct){if(distinct==64)return Busy;unique[distinct++]=id;}
    }
    if(total>LeaseLimit-leaseCount)return Busy;
    if(!count && !resources.retain())return NoMemory;
    const unsigned first=leaseCount;uint32_t result=Success;
    for(unsigned i=0;i<total;++i) {
        const Tegra30SurfaceDMA::Pinned *image=0;
        result=resources.lease(ids[i],roles[i],image);if(result!=Success)break;
        Lease &lease=leases[leaseCount++];lease.id=ids[i];lease.roles=roles[i];lease.image=image;lease.vote=false;
        if(image->surfaceID) {
            result=(uint32_t)TegraDisplay::retainSurfaceGPUUse(image->surfaceID,image->descriptor,(roles[i]&ImageTarget)!=0);
            if(result!=Success)break;lease.vote=true;
        }
    }
    if(result!=Success) {
        // No input/receipt was accepted. Undo only this attempt's new leases.
        while(leaseCount>first) {
            Lease &lease=leases[--leaseCount];
            if(lease.vote)TegraDisplay::releaseSurfaceGPUUse(lease.image->surfaceID,lease.image->descriptor);
            resources.retire(lease.id);memset(&lease,0,sizeof(lease));
        }
        if(!count)resources.dropReference();return result;
    }
    if(!count){pool=&resources;acceptedChannel=&channel;owner=session;base=completed;}
    inputs[count].swap(input);input.recycle();++count;
    Receipt accepted={Version,base+count};reply=accepted;return Success;
}
uint32_t ProgramPending::appendBatch(uint32_t session,TegraSurfaceResources::Pool &resources,
    ProgramBatchInput &batch,TegraHost1x::Channel &channel,Receipt &reply,const Queue *predecessor) {
    if(failed)return Error;
    if(count)return Busy;
    if(!batch.size())return BadArgument;
    Receipt accepted={};
    for(unsigned i=0;i<batch.size();++i) {
        const uint32_t result=appendProgram(session,resources,*batch.item(i),channel,accepted,predecessor);
        if(result!=Success) {
            // No request in this group was launched or published to the
            // caller. Release the entire tentative prefix before returning
            // Busy, which permits a retry of the original immutable group.
            if(!clear()){failed=true;return Error;}
            batch.recycle();return result;
        }
    }
    batch.recycle();reply=accepted;return Success;
}
uint32_t ProgramPending::flush(Queue &queue) {
    if(!count)return NotReady;
    if(failed || launched)return Error;
    if(queue.busy())return Busy;
    uint32_t completed=0;
    if(queue.channel!=acceptedChannel || !acceptedChannel ||
       acceptedChannel->poll(&completed)!=TegraHost1x::Success || completed!=base) {
        failed=true;return Error;
    }
    const ProgramInput *list[ProgramBatchDrawLimit];for(unsigned i=0;i<count;++i)list[i]=&inputs[i];
    Receipt actual={};const uint32_t result=queue.submitProgramBatchChecked(owner,*pool,list,count,actual,true);
    if(result!=Success){failed=true;return Error;}
    launched=true;
    if(actual.fence!=base+count || !clear()){failed=true;return Error;}
    return Success;
}
bool ProgramPending::abandon(uint32_t session,Queue &queue,TegraHost1x::Channel &channel) {
    if(!owns(session))return !count;
    uint32_t completed=0;
    if(queue.busy())queue.poll(&completed);
    if(queue.busy() || channel.poll(&completed)!=TegraHost1x::Success)return false;
    // Closing this unique session revokes its receipts. No success counter is
    // advanced for discarded CPU work, and no accepted request is replayed.
    return clear();
}
}
