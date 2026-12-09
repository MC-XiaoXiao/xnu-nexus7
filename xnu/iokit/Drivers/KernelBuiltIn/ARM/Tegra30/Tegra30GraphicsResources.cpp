/* SPDX-License-Identifier: BSD-2-Clause */
#include "Tegra30GraphicsResources.h"
#include <string.h>
namespace TegraGraphicsResources {
Table::Table():leased(false){memset(resources,0,sizeof(resources));}
bool Table::range(const Resource &r,uint32_t dma,uint32_t bytes) {
    return r.live && bytes && dma>=r.dma && bytes<=r.bytes && dma-r.dma<=r.bytes-bytes;
}
bool Table::add(uint32_t dma,uint32_t bytes,uint32_t roles,const void *backing) {
    if(leased || !backing || !dma || !bytes || !roles || (roles&~31U) ||
       (dma&63) || bytes>0xffffffffU-dma)return false;
    for(unsigned i=0;i<MaxResources;++i)if(resources[i].live) {
        uint32_t end=dma+bytes,old=resources[i].dma+resources[i].bytes;
        if(dma<old && resources[i].dma<end)return false;
    }
    for(unsigned i=0;i<MaxResources;++i)if(!resources[i].live) {
        Resource resource={dma,bytes,roles,backing,true};resources[i]=resource;return true;
    }
    return false;
}
bool Table::remove(uint32_t dma,const void *backing) {
    if(leased || !backing)return false;
    for(unsigned i=0;i<MaxResources;++i)
        if(resources[i].live && resources[i].dma==dma && resources[i].backing==backing) {
            memset(&resources[i],0,sizeof(Resource));return true;
        }
    return false;
}
bool Table::contains(uint32_t dma,uint32_t bytes,uint32_t role) const {
    if(!role || (role&~31U))return false;
    for(unsigned i=0;i<MaxResources;++i)
        if((resources[i].roles&role)==role && range(resources[i],dma,bytes))return true;
    return false;
}
bool Table::validateCopy(const TegraGR3D::CopyQuad &q) const {
    return contains(q.target.buffer.dma,q.target.buffer.bytes,Target) &&
           contains(q.texture.buffer.dma,q.texture.buffer.bytes,Texture) &&
           contains(q.vertices.dma,q.vertices.bytes,Vertex);
}
bool Table::validateSourceOver(const TegraGR3D::SourceOverQuad &q) const {
    return validateCopy(q.source) &&
           contains(q.background.buffer.dma,q.background.buffer.bytes,Texture);
}
bool Table::beginCopy(const TegraGR3D::CopyQuad &q) {
    if(leased || !validateCopy(q))return false;leased=true;return true;
}
bool Table::beginSourceOver(const TegraGR3D::SourceOverQuad &q) {
    if(leased || !validateSourceOver(q))return false;leased=true;return true;
}
void Table::retire(){leased=false;}
}
