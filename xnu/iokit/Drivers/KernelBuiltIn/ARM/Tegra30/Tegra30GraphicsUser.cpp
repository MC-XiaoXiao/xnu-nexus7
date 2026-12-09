/* SPDX-License-Identifier: BSD-2-Clause */
#include "Tegra30GraphicsUser.h"
#include <new>
#include <string.h>
namespace TegraGraphicsUser {
static bool validImage(const Image &i) {
    return i.dma && i.bytes && !(i.dma&63) && i.width && i.height &&
       i.width<=4096 && i.height<=4096 && i.pitch>=i.width*4 &&
       i.pitch<=0x1ffff && !(i.pitch&15) &&
       (i.format==TegraGR3D::RGBA8888 || i.format==TegraGR3D::BGRA8888) &&
       i.bytes>=i.pitch*i.height && i.bytes<=0xffffffffU-i.dma;
}
static bool sameImage(const Image &a,const Image &b) {
    return a.dma==b.dma && a.bytes==b.bytes && a.width==b.width &&
           a.height==b.height && a.pitch==b.pitch && a.format==b.format;
}
Adapter *Adapter::create(const Backend &b,uint32_t id) {
    if(!b.open || !b.submit || !b.wait || !b.present || !b.close || id>=32 || id==26)return 0;
    Adapter *a=new(std::nothrow) Adapter();if(!a)return 0;
    a->backend=b;a->syncpoint=id;a->device=0;a->opened=false;a->contexts=0;
    if(!b.open(b.opaque,&a->device)){delete a;return 0;}
    a->opened=true;return a;
}
Status Adapter::destroy(){if(contexts)return Busy;opened=false;backend.close(backend.opaque,device);delete this;return Ok;}
Context *Adapter::createContext(){
    if(!opened)return 0;Context *c=new(std::nothrow) Context();
    if(c){c->adapter=this;c->lastFence=0;c->drawing=c->pending=false;
        c->hasDrawable=c->hasTexture=c->hasFramebuffer=false;++contexts;}return c;
}
Status Adapter::destroyContext(Context *c){
    if(!c || c->adapter!=this)return Invalid;
    if(c->drawing || (c->pending && !backend.wait(backend.opaque,c->lastFence)))return Busy;
    --contexts;delete c;return Ok;
}
Status Context::attachDrawable(Drawable *d){
    if(!adapter || !adapter->opened || !d || !validImage(d->image))return Invalid;
    if(pending || drawing)return Busy;drawable=*d;hasDrawable=true;return Ok;
}
Status Context::bindTexture(Texture *t){
    if(!adapter || !adapter->opened || !t || !validImage(t->image))return Invalid;
    if(pending || drawing)return Busy;texture=*t;hasTexture=true;return Ok;
}
Status Context::bindFramebuffer(Framebuffer *f){
    if(!adapter || !adapter->opened || !f || !validImage(f->image))return Invalid;
    if(pending || drawing)return Busy;framebuffer=*f;hasFramebuffer=true;return Ok;
}
static TegraGR3D::Image gpuImage(const Image &image) {
    TegraGR3D::Image result={{image.dma,image.bytes},image.width,image.height,image.pitch,image.format};
    return result;
}
Status Context::drawQuad(const TegraGR3D::Buffer &vertexResource,bool linearFilter){
    if(!adapter || !adapter->opened || !hasDrawable || !hasTexture || !hasFramebuffer || drawing)return NotReady;
    if(pending)return Busy;
    if(!sameImage(drawable.image,framebuffer.image))return Invalid;
    TegraGR3D::CopyQuad q={};
    q.target=gpuImage(framebuffer.image);q.texture=gpuImage(texture.image);
    q.vertices=vertexResource;q.linearFilter=linearFilter;
    if(vertexResource.bytes<128 || !vertexResource.dma || (vertexResource.dma&63))return Invalid;
    drawing=true;uint32_t fence=0;
    bool ok=adapter->backend.submit(adapter->backend.opaque,q,&fence);
    drawing=false;if(!ok)return Busy;lastFence=fence;pending=true;return Ok;
}
Status Context::drawSourceOver(const Texture &background,const TegraGR3D::Buffer &vertices,bool linearFilter) {
    if(!adapter || !adapter->opened || !hasDrawable || !hasTexture || !hasFramebuffer || drawing)return NotReady;
    if(pending)return Busy;
    if(!adapter->backend.submitSourceOver)return Unsupported;
    if(!sameImage(drawable.image,framebuffer.image) || !validImage(background.image))return Invalid;
    TegraGR3D::SourceOverQuad q={{gpuImage(framebuffer.image),gpuImage(texture.image),vertices,linearFilter,false},gpuImage(background.image)};
    // Reject invalid geometry and aliasing before invoking the transport.
    // The concrete kernel will validate bindings against owned objects again.
    TegraGR3D::CommandBuffer commands;
    if(!TegraGR3D::buildSourceOverQuad(q,commands,adapter->syncpoint))return Invalid;
    drawing=true;uint32_t fence=0;
    bool ok=adapter->backend.submitSourceOver(adapter->backend.opaque,q,&fence);
    drawing=false;if(!ok)return Busy;lastFence=fence;pending=true;return Ok;
}
Status Context::present(){
    if(!adapter || !adapter->opened || !hasDrawable || !hasFramebuffer || !hasTexture || drawing)return NotReady;
    if(!pending)return NotReady;
    if(!adapter->backend.wait(adapter->backend.opaque,lastFence))return Busy;
    if(!adapter->backend.present(adapter->backend.opaque,drawable.image))return Busy;
    pending=false;return Ok;
}
}
