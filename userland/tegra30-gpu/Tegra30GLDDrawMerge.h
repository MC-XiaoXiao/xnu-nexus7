/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef TEGRA30_GLD_DRAW_MERGE_H
#define TEGRA30_GLD_DRAW_MERGE_H
#include "Tegra30ProgramMergeProfile.h"

namespace TegraGLD {
// On GR3D, normal premultiplied source-over preserves ordering of overlapping
// primitives inside a draw. Other target reads and auxiliary attachments
// retain a draw boundary until their ordering has been verified.
inline bool canMergeDraw(const TegraRender::ProgramFrame &frame,bool premultipliedSourceOver) {
    const TegraGLDFragment::Program &fragment=frame.fragment.code.fragment;
    if((frame.flags&TegraRender::ProgramDepthStencil) || !fragment.batchCount)return false;
    return fragment.pseqToDW==fragment.batchCount-1 ||
        (premultipliedSourceOver && fragment.pseqToDW==fragment.batchCount);
}

inline void copyDrawUniforms(TegraGLDShader::UniformBindings &to,const TegraGLDShader::UniformBindings &from) {
    memcpy(&to,&from,__builtin_offsetof(TegraGLDShader::UniformBindings,vertex));
    memcpy(to.vertex,from.vertex,from.vertexCount*sizeof(from.vertex[0]));
    memcpy(to.fragment,from.fragment,from.fragmentCount*sizeof(from.fragment[0]));
    memcpy(to.samplerUnits,from.samplerUnits,sizeof(from.samplerUnits));
}

inline void copyDrawWindow(TegraRender::ProgramFrame &to,const TegraRender::ProgramFrame &from) {
    typedef TegraRender::ProgramFrame Frame;
    memcpy(&to,&from,__builtin_offsetof(Frame,vertex));
    memcpy(to.attributes,from.attributes,sizeof(Frame)-__builtin_offsetof(Frame,attributes));
    copyDrawUniforms(to.vertexUniforms,from.vertexUniforms);
    copyDrawUniforms(to.fragmentUniforms,from.fragmentUniforms);
}

struct DrawGeometry {
    uint32_t mode,count;
    unsigned listCount() const {return mode==4?count:(count-2)*3;}
    unsigned listVertex(unsigned vertex) const {
        // DRAW_PARAMS selects first-vertex provoking. Use cyclic rotations
        // of the strip/fan triangles to retain both provoking and winding.
        static const uint8_t strip[]={0,1,2,1,3,2};
        static const uint8_t fan[]={1,2,0,2,3,0};
        if(mode==4)return vertex;
        return mode==5?strip[vertex]:fan[vertex];
    }
};

inline bool mergeDrawGeometry(const TegraRender::ProgramFrame &first,const TegraRender::ProgramFrame &second,
                              uint32_t mask,uint32_t *vertices,uint32_t &flags) {
    using namespace TegraRender;
    DrawGeometry a,b;
    if(!decodeProgramPrimitive(first.flags,a.mode,a.count) ||
       !decodeProgramPrimitive(second.flags,b.mode,b.count))return false;
    const unsigned firstCount=a.listCount(),secondCount=b.listCount();
    const unsigned count=firstCount+secondCount;
    uint32_t primitive;
    if(count>programListCapacity(mask) || !encodeProgramPrimitive(4,count,primitive))return false;
    const uint32_t *aInput=(const uint32_t *)(const void *)first.attributes;
    const uint32_t *bInput=(const uint32_t *)(const void *)second.attributes;
    for(unsigned slot=0;slot<16;++slot)if(mask&(1U<<slot)) {
        const uint32_t *left=aInput+programAttributeWordOffset(first.flags,mask,slot);
        const uint32_t *right=bInput+programAttributeWordOffset(second.flags,mask,slot);
        for(unsigned v=0;v<firstCount;++v,vertices+=4)memcpy(vertices,left+a.listVertex(v)*4,16);
        for(unsigned v=0;v<secondCount;++v,vertices+=4)memcpy(vertices,right+b.listVertex(v)*4,16);
    }
    flags=(second.flags&~TegraMergeProfile::GeometryFlags)|primitive;
    return true;
}
}
#endif
