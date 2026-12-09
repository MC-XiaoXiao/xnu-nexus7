/* SPDX-License-Identifier: BSD-2-Clause */
#include "Tegra30GLDTransport.h"
#include "Tegra30RenderProgram.h"
#include "Tegra30ProgramWire.h"
#include "Tegra30GLDProfile.h"
extern "C" int IOConnectCallStructMethod(uint32_t,unsigned int,const void *,size_t,void *,size_t *);
namespace TegraGLDTransport {
static uint32_t submitChecked(const Session *session,const TegraRender::ProgramFrame &frame,
    const TegraGPUProgram::Layout &layout,TegraRender::Receipt *receipt,uint32_t selector) {
    static TegraGLDProfile::Totals transportProfile={};
    TegraGLDProfile::Sample profile(transportProfile,"transport",3);
    if(!session || !session->context || !session->shared || !receipt)return TegraRender::BadArgument;
    uint32_t checked=TegraRender::validateProgramFrameState(frame,layout);
    if(checked!=TegraRender::Success)return checked;
    TegraRender::Receipt reply={};size_t bytes=sizeof(reply);
    const size_t inputBytes=(frame.flags&TegraRender::ProgramPolygonOffset)?sizeof(frame):
        (frame.flags&TegraRender::ProgramDepthStencil)?TegraRender::DepthStencilProgramFrameBytes:
        (frame.flags&TegraRender::ProgramDepthRange)?TegraRender::DepthRangeProgramFrameBytes:
        (frame.flags&TegraRender::ProgramRasterExtensionFlags)?TegraRender::RasterProgramFrameBytes:
        TegraRender::LegacyProgramFrameBytes;
    profile.mark(); // Frame/raster validation.
    uint32_t packed[TegraRender::ProgramWireBytes/4];
    const size_t packedBytes=TegraRender::packActiveProgram(frame,packed);
    profile.mark(); // Wire encoding.
    uint32_t result=(uint32_t)IOConnectCallStructMethod(session->context,selector,
        packedBytes?(const void *)packed:&frame,packedBytes?packedBytes:inputBytes,&reply,&bytes);
    profile.mark(); // IOKit/Mach/kernel admission.
    if(result)return result;
    if(bytes!=sizeof(reply) || reply.version!=TegraRender::Version)return TegraRender::Error;
    *receipt=reply;return TegraRender::Success;
}
uint32_t submitCheckedProgram(const Session *session,const TegraRender::ProgramFrame &frame,
    const TegraGPUProgram::Layout &layout,TegraRender::Receipt *receipt) {
    return submitChecked(session,frame,layout,receipt,TegraRender::SubmitProgramSelector);
}
uint32_t enqueueCheckedProgram(const Session *session,const TegraRender::ProgramFrame &frame,
    const TegraGPUProgram::Layout &layout,TegraRender::Receipt *receipt) {
    return submitChecked(session,frame,layout,receipt,TegraRender::EnqueueProgramSelector);
}
uint32_t submitProgram(const Session *session,const TegraRender::ProgramFrame &frame,TegraRender::Receipt *receipt) {
    if(!session || !session->context || !session->shared || !receipt)return TegraRender::BadArgument;
    TegraGPUProgram::Layout layout;
    uint32_t checked=TegraRender::validateProgramFrame(frame,layout);
    if(checked!=TegraRender::Success)return checked;
    return submitCheckedProgram(session,frame,layout,receipt);
}
}
