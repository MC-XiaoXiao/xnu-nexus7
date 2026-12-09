/* Native iOS6 background-view sizing for the Nexus7's 800x1280 panel.
 * Only the two original Linen assets are tagged. Foreground views and
 * compositor coordinates remain under UIKit's ordinary layout rules. */
typedef void *id;
typedef void *SEL;
typedef void *Class;
typedef void *Method;
typedef void (*IMP)(void);
typedef unsigned long size_t;
typedef struct { float x,y,w,h; } Rect;
extern Class objc_getClass(const char *);
extern SEL sel_registerName(const char *);
extern Method class_getClassMethod(Class,SEL);
extern Method class_getInstanceMethod(Class,SEL);
extern Class object_getClass(id);
extern IMP method_getImplementation(Method);
extern const char *method_getTypeEncoding(Method);
extern IMP method_setImplementation(Method,IMP);
extern signed char class_addMethod(Class,SEL,IMP,const char *);
extern void objc_setAssociatedObject(id,const void *,id,unsigned long);
extern id objc_getAssociatedObject(id,const void *);
extern void objc_msgSend(void);
extern void objc_msgSend_stret(void *,id,SEL);
extern int strcmp(const char *,const char *);
extern const char *getprogname(void);
extern void *fopen(const char *,const char *);
extern int fprintf(void *,const char *,...);
extern int fclose(void *);

static Class imageClass;
static char linenKey,fittingKey;
static unsigned adjusted;
static id (*originalDeviceImage)(id,SEL,id);
static id (*originalImage)(id,SEL,id);
static void (*originalMove)(id,SEL);
static void (*originalSetImage)(id,SEL,id);
static SEL sImage,sSuperview,sBounds,sFrame,sMainScreen,sSetFrame,sSetAutoresizing,sSetMode,sSetClips,sUTF8;
static const char *program;

static id send0(id obj,SEL selector) {
    return ((id (*)(id,SEL))objc_msgSend)(obj,selector);
}
static Rect rect(id obj,SEL selector) {
    Rect value={0,0,0,0};
    if(obj)objc_msgSend_stret(&value,obj,selector);
    return value;
}
static int linen(id name) {
    const char *text=(const char *)send0(name,sUTF8);
    return text && (!strcmp(text,"Linen") || !strcmp(text,"BuddyLinen"));
}
static id deviceImage(id obj,SEL selector,id name) {
    id image=originalDeviceImage(obj,selector,name);
    if(image && linen(name))objc_setAssociatedObject(image,&linenKey,(id)imageClass,0);
    return image;
}
static id namedImage(id obj,SEL selector,id name) {
    id image=originalImage(obj,selector,name);
    if(image && linen(name))objc_setAssociatedObject(image,&linenKey,(id)imageClass,0);
    return image;
}
static void fit(id view) {
    if(objc_getAssociatedObject(view,&fittingKey))return;
    id image=send0(view,sImage);
    if(!image || objc_getAssociatedObject(image,&linenKey)!=(id)imageClass)return;
    id parent=send0(view,sSuperview);
    if(!parent)return;
    Rect screen=rect(send0((id)objc_getClass("UIScreen"),sMainScreen),sBounds);
    if(screen.w!=800 || screen.h!=1280)return;
    Rect bounds=rect(parent,sBounds),before=rect(view,sFrame);
    // Full-width page backgrounds only. A Linen image used in a small
    // table cell, popover, or control must keep its requested layout.
    if(bounds.w!=screen.w || bounds.h<screen.h-64 || bounds.h>screen.h)return;
    if(before.x!=bounds.x || before.y!=bounds.y)return;
    objc_setAssociatedObject(view,&fittingKey,(id)imageClass,0);
    ((void (*)(id,SEL,unsigned))objc_msgSend)(view,sSetAutoresizing,18);
    ((void (*)(id,SEL,unsigned))objc_msgSend)(view,sSetMode,2); /* aspect fill */
    ((void (*)(id,SEL,unsigned))objc_msgSend)(view,sSetClips,1);
    ((void (*)(id,SEL,Rect))objc_msgSend)(view,sSetFrame,bounds);
    objc_setAssociatedObject(view,&fittingKey,(id)0,0);
    if(adjusted++<8) {
        const char *path=!strcmp(program,"Setup")?
            "/private/var/tmp/nexus7-setup-ui-layout-Setup.log":
            "/private/var/tmp/nexus7-setup-ui-layout-SpringBoard.log";
        void *log=fopen(path,"a");
        if(log){fprintf(log,"LINEN_FIT process=%s before=%.0f,%.0f,%.0f,%.0f parent=%.0f,%.0f,%.0f,%.0f\n",
            program,before.x,before.y,before.w,before.h,bounds.x,bounds.y,bounds.w,bounds.h);fclose(log);}
    }
}
static void moved(id obj,SEL selector) {
    originalMove(obj,selector);
    fit(obj);
}
static void setImage(id obj,SEL selector,id image) {
    originalSetImage(obj,selector,image);
    fit(obj);
}
static IMP replace(Class cls,SEL sel,IMP hook) {
    Method method=class_getInstanceMethod(cls,sel);
    if(!method)return (IMP)0;
    IMP before=method_getImplementation(method);
    // Add an override when the implementation belongs to a superclass;
    // never replace UIView's inherited method for unrelated view classes.
    if(!class_addMethod(cls,sel,hook,method_getTypeEncoding(method)))
        method_setImplementation(method,hook);
    return before;
}
__attribute__((constructor)) static void install(void) {
    program=getprogname();
    if(!program || (strcmp(program,"Setup") && strcmp(program,"SpringBoard")))return;
    imageClass=objc_getClass("UIImage");Class viewClass=objc_getClass("UIImageView");
    if(!imageClass || !viewClass)return;
    sImage=sel_registerName("image");sSuperview=sel_registerName("superview");
    sBounds=sel_registerName("bounds");sFrame=sel_registerName("frame");
    sMainScreen=sel_registerName("mainScreen");sSetFrame=sel_registerName("setFrame:");
    sSetAutoresizing=sel_registerName("setAutoresizingMask:");sSetMode=sel_registerName("setContentMode:");
    sSetClips=sel_registerName("setClipsToBounds:");sUTF8=sel_registerName("UTF8String");
    SEL dev=sel_registerName("_deviceSpecificImageNamed:"),named=sel_registerName("imageNamed:");
    Method dm=class_getClassMethod(imageClass,dev),im=class_getClassMethod(imageClass,named);
    if(!dm || !im || !class_getInstanceMethod(viewClass,sel_registerName("didMoveToSuperview")) ||
       !class_getInstanceMethod(viewClass,sel_registerName("setImage:")))return;
    originalDeviceImage=(id (*)(id,SEL,id))replace(object_getClass((id)imageClass),dev,(IMP)deviceImage);
    originalImage=(id (*)(id,SEL,id))replace(object_getClass((id)imageClass),named,(IMP)namedImage);
    originalMove=(void (*)(id,SEL))replace(viewClass,sel_registerName("didMoveToSuperview"),(IMP)moved);
    originalSetImage=(void (*)(id,SEL,id))replace(viewClass,sel_registerName("setImage:"),(IMP)setImage);
    const char *path=!strcmp(program,"Setup")?
        "/private/var/tmp/nexus7-setup-ui-layout-Setup.log":
        "/private/var/tmp/nexus7-setup-ui-layout-SpringBoard.log";
    void *log=fopen(path,"a");
    if(log){fprintf(log,"LINEN_HOOKS process=%s installed=1\n",program);fclose(log);}
}
