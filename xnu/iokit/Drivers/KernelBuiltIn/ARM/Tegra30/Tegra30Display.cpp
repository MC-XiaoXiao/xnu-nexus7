/* SPDX-License-Identifier: BSD-2-Clause
 * Grouper LCD: adopt a validated U-Boot DC1/window-A RGB565 scanout and expose
 * iOS6's linear CPU IOSurface + IOMobileFramebuffer subset. The loader owns
 * PLLD, RGB/LVDS bridge, panel rails and PWM. No guessed GPU/power ABI.
 * Opt in with nexus7_display=1; existing bring-up is unaffected otherwise.
 */
#if defined(BOARD_CONFIG_TEGRA30_NEXUS7)
#include <IOKit/IOService.h>
#include <IOKit/IOUserClient.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <libkern/c++/OSData.h>
#include "Tegra30Surface.h"
extern "C" {
#include <pexpert/pexpert.h>
#include <pexpert/boot.h>
#include <pexpert/device_tree.h>
#include <mach/mach_time.h>
#include <kern/clock.h>
extern unsigned int serialmode;
extern int switch_to_serial_console(void);
}
using namespace TegraDisplay;
namespace {
// Tegra registers use WORD indices. DC_CMD_INT_STATUS is W1C.
enum { DCCommand=0x032, DCStatus=0x037, DCMask=0x038, DCEnable=0x039,
       DCAccess=0x040, DCHeader=0x042, DCActive=0x409,
       WinOptions=0x700, WinSwap=0x701, WinDepth=0x703, WinPosition=0x704,
       WinSize=0x705, WinPrescaled=0x706, WinDDA=0x709, WinStride=0x70a,
       WinAddressMode=0x70d, WinBase=0x800, WinHOffset=0x806, WinVOffset=0x808,
       VBlank=1U<<2 };
class DisplayState {
public:
    IOMemoryMap *dcMap,*fbMap,*carMap;
    IOMemoryDescriptor *dcMemory,*fbMemory,*carMemory;
    volatile uint32_t *dc;
    volatile uint8_t *fb;
    uint32_t row,base,savedMask,savedEnable;
    uint64_t edge,edgeTime,previousTime,interval;
    bool ready,configured;
    uint32_t read(unsigned r) { OSSynchronizeIO(); return dc[r]; }
    void write(unsigned r,uint32_t v) { dc[r]=v; OSSynchronizeIO(); }
    bool sample() {
        if (!(read(DCStatus)&VBlank)) return false;
        write(DCStatus,VBlank);
        previousTime=edgeTime; edgeTime=mach_absolute_time();
        interval=previousTime?edgeTime-previousTime:0; ++edge;
        return true;
    }
    bool mode() {
        uint32_t access=read(DCAccess),header=read(DCHeader);
        write(DCAccess,(access&~1U)|1U); write(DCHeader,1U<<4);
        bool valid=(read(DCCommand)&0x60)==0x20 && read(DCActive)==(Height<<16|Width) &&
            window(read(WinOptions),read(WinHOffset),read(WinVOffset),read(WinDDA)) &&
            read(WinDepth)==6 && read(WinSwap)==0 && read(WinBase)==base &&
            read(WinPosition)==0 && read(WinSize)==(Height<<16|Width) &&
            read(WinPrescaled)==(Height<<16|Width*2) &&
            (read(WinStride)&0xffff)==row && read(WinAddressMode)==0 &&
            read(0x707)==0 && read(0x708)==0;
        for(unsigned index=1;valid && index<3;++index) {
            write(DCHeader,1U<<(4+index)); valid=!(read(WinOptions)&(1U<<30));
        }
        write(DCHeader,header); write(DCAccess,access); return valid;
    }
    void pause() { IOSleep(1); }
    IOReturn present(uint32_t id) {
        if(!ready || !mode()) return kIOReturnNotReady;
        Surface *s=surfaceState.find(id);
        if(!s) return kIOReturnNotFound;
        if(s->g.width!=Width || s->g.height!=Height) return kIOReturnUnsupported;
        IOReturn synchronized=refreshSurfaceBacking(*s);if(synchronized!=kIOReturnSuccess)return synchronized;
        // Reserved scanout is mapped uncached. Never flush a user-controlled PA.
        convert(fb,row,(const uint8_t *)s->pixels->getBytesNoCopy(),s->g);
        OSSynchronizeIO();
        // Discard a stale edge AFTER all writes; success requires a later edge.
        IOReturn result=waitNextFrame(*this)?kIOReturnSuccess:kIOReturnTimeout;
        int trace=0;static unsigned traced;
        if(traced<16 && PE_parse_boot_argn("nexus7_setup_trace",&trace,sizeof(trace)) && trace) {
            ++traced;uint32_t nonblack=0,hash=2166136261U;
            const uint8_t *pixels=(const uint8_t *)s->pixels->getBytesNoCopy();
            for(unsigned y=0;y<Height;++y)for(unsigned x=0;x<Width;++x) {
                const uint8_t *p=pixels+y*s->g.row+x*4;
                nonblack+=(p[0]|p[1]|p[2])!=0;
                hash=(hash^p[0])*16777619U;hash=(hash^p[1])*16777619U;
                hash=(hash^p[2])*16777619U;hash=(hash^p[3])*16777619U;
            }
            IOLog("[tegra-display] present surface=%u nonblack=%u hash=%x edge=%llu result=%x\n",
                id,nonblack,hash,edge,result);
        }
        return result;
    }
    bool initialize();
    void cleanup();
};
static DisplayState state;
static bool mapPhysical(uint32_t base,uint32_t size,IOMemoryDescriptor **memory,IOMemoryMap **mapping) {
    *memory=IOMemoryDescriptor::withPhysicalAddress(base,size,kIODirectionInOut);
    if(!*memory) return false;
    *mapping=(*memory)->map(kIOMapAnywhere|kIOMapInhibitCache);
    return *mapping && (*mapping)->getAddress();
}
bool DisplayState::initialize() {
    bzero(this,sizeof(*this)); if(!surfaceState.initialize()){IOLog("[tegra-display] surface allocator unavailable\n");return false;}
    boot_args *args=(boot_args *)PE_state.bootArgs;
    if(!args) return false;
    base=args->Video.v_baseAddr; row=args->Video.v_rowBytes;
    if(!framebuffer(base,row,args->Video.v_width,args->Video.v_height,args->Video.v_depth,
                    args->physBase,args->memSize)) {IOLog("[tegra-display] invalid boot framebuffer base=%x row=%u size=%ux%u depth=%u ram=%x+%x\n",base,row,args->Video.v_width,args->Video.v_height,args->Video.v_depth,args->physBase,args->memSize);return false;}
    // IOKit has already imported and freed the flat loader tree. Read its
    // retained registry copy rather than the early-boot DTLookupEntry API.
    IORegistryEntry *entry=IORegistryEntry::fromPath("/chosen/memory-map",gIODTPlane);
    OSData *range=entry?OSDynamicCast(OSData,entry->getProperty("Framebuffer")):0;
    uint32_t pair[2]={0,0};
    bool reserved=range && range->getLength()==sizeof(pair);
    if(reserved)memcpy(pair,range->getBytesNoCopy(),sizeof(pair));
    if(entry)entry->release();
    if(!reserved){IOLog("[tegra-display] missing framebuffer reservation\n");return false;}
    if(pair[0]!=base || pair[1]!=row*Height) {IOLog("[tegra-display] reservation mismatch %x+%x expected %x+%x\n",pair[0],pair[1],base,row*Height);return false;}
    if(!mapPhysical(0x60006000,0x1000,&carMemory,&carMap)) return false;
    volatile uint32_t *car=(volatile uint32_t *)carMap->getAddress();
    OSSynchronizeIO();
    // Check DC1 and host1x clocks/resets before accessing their bus.
    const uint32_t clocks=(1U<<27)|(1U<<28);
    if((car[0x004/4]&clocks) || (car[0x010/4]&clocks)!=clocks) {IOLog("[tegra-display] clocks/reset mismatch %x %x\n",car[0x004/4],car[0x010/4]);return false;}
    if(!mapPhysical(0x54200000,0x40000,&dcMemory,&dcMap)) return false;
    dc=(volatile uint32_t *)dcMap->getAddress();
    if(!mode()) {IOLog("[tegra-display] loader window mode mismatch\n");return false;}
    if(!mapPhysical(base,row*Height,&fbMemory,&fbMap)) return false;
    fb=(volatile uint8_t *)fbMap->getAddress();
    savedMask=read(DCMask); savedEnable=read(DCEnable);
    write(DCMask,savedMask&~VBlank); write(DCEnable,savedEnable|VBlank); configured=true;
    write(DCStatus,VBlank);
    Geometry g={0,0,Width,Height,BGRA,4,Width*4,Width*Height*4};
    if(!surfaceState.allocate(g)) return false;
    for(unsigned i=0;i<100;++i) {
        if(sample()){ready=true;return true;}
        IOSleep(1);
    }
    IOLog("[tegra-display] no hardware vblank edge\n");return false;
}
void DisplayState::cleanup() {
    ready=false;
    if(configured && dc) { write(DCEnable,savedEnable); write(DCMask,savedMask); }
    surfaceState.cleanup();
    if(fbMap)fbMap->release(); if(dcMap)dcMap->release(); if(carMap)carMap->release();
    if(fbMemory)fbMemory->release(); if(dcMemory)dcMemory->release(); if(carMemory)carMemory->release();
    bzero(this,sizeof(*this));
}
static bool shape(IOExternalMethodArguments *a,unsigned si,unsigned bi,unsigned so,unsigned bo) {
    return a && !a->structureInputDescriptor && !a->structureOutputDescriptor &&
        a->scalarInputCount==si && (!si || a->scalarInput) &&
        a->structureInputSize==bi && (!bi || a->structureInput) &&
        a->scalarOutputCount==so && (!so || a->scalarOutput) &&
        a->structureOutputSize==bo && (!bo || a->structureOutput);
}

}

static IOReturn openClient(IOService *service,IOUserClient *c,task_t t,void *security,UInt32 type,
                           OSDictionary *p,IOUserClient **out) {
    if(!out || type!=0){if(c)c->release();return kIOReturnBadArgument;}*out=0;
    if(!c)return kIOReturnNoMemory;
    if(!c->initWithTask(t,security,type,p)){c->release();return kIOReturnNoMemory;}
    if(!c->attach(service)){c->release();return kIOReturnError;}
    if(!c->start(service)){c->detach(service);c->release();return kIOReturnError;}
    *out=c;return kIOReturnSuccess;
}

class Tegra30FramebufferClient : public IOUserClient {
    OSDeclareDefaultStructors(Tegra30FramebufferClient)
    IOWorkLoop *loop;
    IOTimerEventSource *timer;
    mach_port_t port;
    io_user_reference_t callback,refcon;
    uint32_t nextTransaction,active;
    struct Fence { uint32_t id; IOReturn result; } fences[32];
    uint64_t seenEdge;
    bool closed,providerOpen;
    static void tick(OSObject *,IOTimerEventSource *);
public:
    virtual bool initWithTask(task_t,void *,UInt32,OSDictionary *);
    virtual bool start(IOService *);
    virtual void free();
    virtual IOReturn clientClose();
    virtual IOService *getService() { return getProvider(); }
    virtual IOReturn registerNotificationPort(mach_port_t,UInt32,io_user_reference_t);
    virtual IOReturn externalMethod(uint32_t,IOExternalMethodArguments *,IOExternalMethodDispatch * =0,OSObject * =0,void * =0);
};
class IOMobileFramebuffer : public IOService {
    OSDeclareDefaultStructors(IOMobileFramebuffer)
public:
    virtual IOReturn newUserClient(task_t,void *,UInt32,OSDictionary *,IOUserClient **);
};
class AppleCLCD : public IOMobileFramebuffer { OSDeclareDefaultStructors(AppleCLCD) };
OSDefineMetaClassAndStructors(Tegra30FramebufferClient,IOUserClient)
OSDefineMetaClassAndStructors(IOMobileFramebuffer,IOService)
OSDefineMetaClassAndStructors(AppleCLCD,IOMobileFramebuffer)
bool Tegra30FramebufferClient::initWithTask(task_t t,void *s,UInt32 type,OSDictionary *p) {
    loop=0;timer=0;port=MACH_PORT_NULL;callback=refcon=0;
    closed=providerOpen=false;nextTransaction=active=0;seenEdge=0;bzero(fences,sizeof(fences));
    if(!t || !IOUserClient::initWithTask(t,s,type,p))return false;
    loop=IOWorkLoop::workLoop();timer=IOTimerEventSource::timerEventSource(this,&Tegra30FramebufferClient::tick);
    return loop && timer && loop->addEventSource(timer)==kIOReturnSuccess;
}
bool Tegra30FramebufferClient::start(IOService *p) {
    if(!IOUserClient::start(p))return false;
    providerOpen=p->open(this);return providerOpen;
}
IOReturn Tegra30FramebufferClient::clientClose() {
    IOLockLock(surfaceState.lock);closed=true;callback=0;active=0;
    if(timer)timer->cancelTimeout();
    if(port){releaseNotificationPort(port);port=MACH_PORT_NULL;}
    IOLockUnlock(surfaceState.lock);
    if(providerOpen){getProvider()->close(this);providerOpen=false;}
    terminate();return kIOReturnSuccess;
}
void Tegra30FramebufferClient::free() {
    if(timer)timer->cancelTimeout();
    if(loop && timer)loop->removeEventSource(timer);
    if(timer)timer->release();if(loop)loop->release();
    if(port)releaseNotificationPort(port);
    if(providerOpen && getProvider())getProvider()->close(this);
    IOUserClient::free();
}
IOReturn Tegra30FramebufferClient::registerNotificationPort(mach_port_t p,UInt32 type,io_user_reference_t) {
    if(type!=0)return kIOReturnUnsupported;
    IOLockLock(surfaceState.lock);
    if(closed){IOLockUnlock(surfaceState.lock);return kIOReturnNotReady;}
    if(port)releaseNotificationPort(port);port=p;seenEdge=state.edge;
    if(port && callback)timer->setTimeoutUS(1000);else timer->cancelTimeout();
    IOLockUnlock(surfaceState.lock);return kIOReturnSuccess;
}
void Tegra30FramebufferClient::tick(OSObject *o,IOTimerEventSource *sender) {
    Tegra30FramebufferClient *c=OSDynamicCast(Tegra30FramebufferClient,o);if(!c)return;
    IOLockLock(surfaceState.lock);
    if(c->closed || !state.ready || !c->port || !c->callback){IOLockUnlock(surfaceState.lock);return;}
    state.sample();
    if(state.edge!=c->seenEdge) {
        c->seenEdge=state.edge;
        // Time of hardware-status observation, not a synthesized 60Hz clock.
        uint64_t now=state.edgeTime,delta=state.interval;
        io_user_reference_t values[6]={(uint32_t)now,(uint32_t)(now>>32),
            (uint32_t)now,(uint32_t)(now>>32),(uint32_t)delta,(uint32_t)(delta>>32)};
        OSAsyncReference64 reference;bzero(reference,sizeof(reference));
        setAsyncReference64(reference,c->port,c->callback,c->refcon);
        if(sendAsyncResult64(reference,kIOReturnSuccess,values,6)!=kIOReturnSuccess)c->callback=0;
    }
    if(c->callback)sender->setTimeoutUS(1000);
    IOLockUnlock(surfaceState.lock);
}
IOReturn Tegra30FramebufferClient::externalMethod(uint32_t sel,IOExternalMethodArguments *a,
                                                IOExternalMethodDispatch *,OSObject *,void *) {
    if(!a || a->structureInputDescriptor || a->structureOutputDescriptor)return kIOReturnBadArgument;
    IOLockLock(surfaceState.lock);IOReturn result=kIOReturnUnsupported;
    if(closed || !state.ready){IOLockUnlock(surfaceState.lock);return kIOReturnNotReady;}
    if(sel==3 && shape(a,0,0,1,0)){a->scalarOutput[0]=1;result=kIOReturnSuccess;}
    else if(sel==8 && shape(a,0,0,2,0)) {
        a->scalarOutput[0]=Width;a->scalarOutput[1]=Height;result=kIOReturnSuccess;
    } else if(sel==18 && shape(a,0,0,1,0)){a->scalarOutput[0]=1;result=kIOReturnSuccess;}
    else if(sel==4 && shape(a,0,0,1,0)) {
        if(active)result=kIOReturnBusy;
        else if(nextTransaction==0xffffffffU)result=kIOReturnNoResources;
        else {active=++nextTransaction;a->scalarOutput[0]=active;result=kIOReturnSuccess;}
    } else if(sel==5 && shape(a,0,SwapBytes,0,0)) {
        uint32_t words[SwapBytes/4];memcpy(words,a->structureInput,sizeof(words));
        if(!swap(words,active)) {
            result=kIOReturnBadArgument;
            static bool dumped;
            if(!dumped) {
                dumped=true;IOLog("[tegra-display] rejected swap active=%u\n",active);
                for(unsigned i=0;i<SwapBytes/4;i+=6)
                    IOLog("[tegra-display] swap[%u]=%x,%x,%x,%x,%x,%x\n",i,
                        words[i],words[i+1],words[i+2],words[i+3],words[i+4],words[i+5]);
            }
        }
        else {
            result=state.present(words[1]);Fence *f=&fences[active%32];
            f->id=active;f->result=result;active=0;
        }
    } else if(sel==6 && shape(a,3,0,0,0)) {
        uint64_t id=a->scalarInput[0],options=a->scalarInput[1];
        if(id>0xffffffffULL || options>0xffffffffULL || (options&~0x80000003ULL))result=kIOReturnBadArgument;
        else if(!id)result=nextTransaction?kIOReturnNotFound:kIOReturnSuccess;
        else {
            Fence *f=&fences[(uint32_t)id%32];
            // Submissions are synchronous and bounded to100ms. Only completed
            // records may satisfy a wait; a timeout is never converted to success.
            result=f->id==id?f->result:(id==active?kIOReturnNotReady:kIOReturnNotFound);
        }
    } else if(sel==9 && shape(a,2,0,0,0)) {
        if(a->scalarInput[0]>0xffffffffULL || a->scalarInput[1]>0xffffffffULL)result=kIOReturnBadArgument;
        else {
            callback=a->scalarInput[0];refcon=a->scalarInput[1];seenEdge=state.edge;
            if(port && callback)timer->setTimeoutUS(1000);else timer->cancelTimeout();result=kIOReturnSuccess;
        }
    }
    int trace=0;static unsigned traceCount;
    if(result!=kIOReturnSuccess && traceCount<64 &&
       PE_parse_boot_argn("nexus7_setup_trace",&trace,sizeof(trace)) && trace) {
        ++traceCount;IOLog("[tegra-display] selector=%u in=%u/%u out=%u/%u result=%x\n",
            sel,a->scalarInputCount,(unsigned)a->structureInputSize,a->scalarOutputCount,
            (unsigned)a->structureOutputSize,result);
    }
    IOLockUnlock(surfaceState.lock);return result;
}
IOReturn IOMobileFramebuffer::newUserClient(task_t t,void *s,UInt32 type,OSDictionary *p,IOUserClient **out) {
    return openClient(this,new Tegra30FramebufferClient,t,s,type,p,out);
}

void tegra30_register_display(IOService *platform) {
    int enabled=0;
    if(!PE_parse_boot_argn("nexus7_display",&enabled,sizeof(enabled)) || enabled!=1)return;
    if(state.ready)return;
    if(!state.initialize()) {
        state.cleanup();IOLog("[tegra-display] rejected missing/unsupported loader scanout\n");return;
    }
    IOService *surfaces=tegra30_create_surface_service();
    IOMobileFramebuffer *display=new AppleCLCD;
    bool sa=false,da=false;
    bool ok=surfaces && display && surfaces->init() && display->init();
    if(ok){sa=surfaces->attach(platform);da=display->attach(platform);ok=sa && da;}
    if(ok)ok=surfaces->start(platform) && display->start(platform);
    if(!ok) {
        if(da)display->detach(platform);if(sa)surfaces->detach(platform);
        if(display)display->release();if(surfaces)surfaces->release();
        state.cleanup();IOLog("[tegra-display] service registration failed\n");return;
    }
    display->setName("Tegra30LCD");
    display->setProperty("Built-In",true);display->setProperty("IOFBWidth",(UInt32)Width,32);
    display->setProperty("IOFBHeight",(UInt32)Height,32);
    display->setProperty("Tegra30Backend","DC1 RGB565 / CPU linear BGRA-RGBA");
    surfaces->setName("IOCoreSurfaceRoot");
    // Releasing scanout must not silence /dev/console diagnostics over UART.
    if(serialmode&2)switch_to_serial_console();
    initialize_screen(0,kPEReleaseScreen);
    surfaceState.ready=true;
    surfaces->registerService();display->registerService();
    IOLog("[tegra-display] online 800x1280 RGB565 stride=%u PA=%08x; iOS6 CPU surfaces\n",state.row,state.base);
    surfaces->release();display->release();
}
#endif
