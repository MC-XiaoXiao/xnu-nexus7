/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef TEGRA30_GRAPHICS_USER_H
#define TEGRA30_GRAPHICS_USER_H
#include <stdint.h>
#include "Tegra30GR3D.h"
namespace TegraGraphicsUser {
enum Status { Ok=0, Invalid=-1, Unsupported=-2, NotReady=-3, Busy=-4 };
struct Image { uint32_t dma,bytes,width,height,pitch,format; };
struct Drawable { Image image; };
struct Texture { Image image; };
struct Framebuffer { Image image; };
struct Backend {
    void *opaque;
    bool (*open)(void *,uint32_t *device);
    bool (*submit)(void *,const TegraGR3D::CopyQuad &,uint32_t *fence);
    bool (*wait)(void *,uint32_t fence);
    bool (*present)(void *,const Image &);
    void (*close)(void *,uint32_t device);
    bool (*submitSourceOver)(void *,const TegraGR3D::SourceOverQuad &,uint32_t *fence);
};
struct Context;
// Internal renderer adapter, not an Apple GLD dispatch object. Calls must be
// serialized by the owning GLD context. Kernel provider validates all bindings.
struct Adapter {
    Backend backend;uint32_t device,syncpoint;bool opened;
    unsigned contexts;
    static Adapter *create(const Backend &,uint32_t syncpoint);
    Status destroy();
    Context *createContext();
    Status destroyContext(Context *);
};
struct Context {
    Adapter *adapter;Drawable drawable;Texture texture;Framebuffer framebuffer;
    uint32_t lastFence;bool drawing,pending,hasDrawable,hasTexture,hasFramebuffer;
    Status attachDrawable(Drawable *);
    Status bindTexture(Texture *);
    Status bindFramebuffer(Framebuffer *);
    Status drawQuad(const TegraGR3D::Buffer &vertexResource,bool linearFilter);
    // Full-image composition. Background must remain owned until completion.
    // Missing backend support returns Unsupported without submitting a copy.
    Status drawSourceOver(const Texture &background,const TegraGR3D::Buffer &,bool linearFilter);
    Status present();
};
}
#endif
