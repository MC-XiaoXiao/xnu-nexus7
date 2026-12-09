/* SPDX-License-Identifier: BSD-2-Clause */
#include "IOAudio2Device.h"
#include <IOKit/IOLib.h>
#include <mach/task_info.h>
#include <kern/task.h>
#include <libkern/c++/OSArray.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSBoolean.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSString.h>
OSDefineMetaClassAndAbstractStructors(IOAudio2Device,IOService)
OSDefineMetaClassAndStructors(IOAudio2DeviceUserClient,IOUserClient)
namespace {
bool audioClientAllowed(task_t task) {
    if (!task) return false;
    security_token_t token;
    mach_msg_type_number_t count=TASK_SECURITY_TOKEN_COUNT;
    int result=task_info(task,TASK_SECURITY_TOKEN,(task_info_t)&token,&count);
    bool allowed=result==KERN_SUCCESS && (token.val[0]==0 || token.val[0]==501);
    if (!allowed) IOLog("[audio] HAL authorization failed=%u uid=%u\n",result,result==KERN_SUCCESS?token.val[0]:~0U);
    return allowed; // iOS audio service runs as mobile.
}

bool number(OSDictionary *d,const char *key,uint64_t value,unsigned bits=32) {
    OSNumber *n=OSNumber::withNumber(value,bits);if (!n) return false;
    bool ok=d->setObject(key,n);n->release();return ok;
}
OSDictionary *format(bool ranged) {
    OSDictionary *d=OSDictionary::withCapacity(12);if (!d) return 0;
    bool ok=number(d,"sample rate",uint64_t(NexusAudio::Rate)<<32,64) &&
        number(d,"format ID",0x6c70636d) && number(d,"format flags",12) &&
        number(d,"bytes per packet",4) && number(d,"frames per packet",1) &&
        number(d,"bytes per frame",4) && number(d,"channels per frame",2) && number(d,"bits per channel",16);
    if (ranged) ok=ok && number(d,"min sample rate",uint64_t(NexusAudio::Rate)<<32,64) &&
        number(d,"max sample rate",uint64_t(NexusAudio::Rate)<<32,64);
    if (!ok) {d->release();return 0;}return d;
}
OSArray *stream(bool input) {
    OSArray *a=OSArray::withCapacity(1),*formats=OSArray::withCapacity(1);
    OSDictionary *s=OSDictionary::withCapacity(6),*f=format(false),*range=format(true);
    bool ok=a && formats && s && f && range;
    if (ok) ok=number(s,"stream ID",input?NexusAudio::InputID:NexusAudio::OutputID) &&
        number(s,"starting channel",1) && number(s,"terminal type",input?0x6d696372:0x73706b72) &&
        number(s,"buffer mapping options",1) && s->setObject("current format",f) &&
        formats->setObject(range) && s->setObject("available formats",formats) && a->setObject(s);
    if (formats) formats->release();if (s) s->release();if (f) f->release();if (range) range->release();
    if (!ok && a) {a->release();a=0;}return a;
}
OSArray *controls() {
    OSArray *a=OSArray::withCapacity(8);if (!a) return 0;
    for (unsigned i=0;i<8;++i) {
        unsigned id=i+1,kind=i==6?1:i==7?0:i%3;bool input=i>=3 && i<6,digital=i>=6;
        OSDictionary *d=OSDictionary::withCapacity(12);OSArray *items=OSArray::withCapacity(1);
        OSDictionary *item=OSDictionary::withCapacity(4);
        bool ok=d && items && item;
        if (ok) ok=number(d,"control ID",id) && number(d,"scope",input?0x696e7074:0x6f757470) &&
            // VirtualAudio's Codec_Aspen uses element 4 for its speaker port.
            number(d,"element",!input && !digital && kind<2?4:0) && number(d,"class",i==6?0x646d7574:kind==0?0x766c6d65:kind==1?0x6d757465:0x64737263) &&
            number(d,"base class",kind==0?0x6c65766c:kind==1?0x746f676c:0x736c6472) &&
            number(d,"value",kind==0?(digital?175:input?47:29):kind==1?0:input?0x696d6963:0x73706b72) &&
            d->setObject("read only",kOSBooleanFalse);
        if (ok && kind==0) {
            // Signed 32.32 dB, as read by CACFDictionary::GetFixed64.
            ok=number(d,"minimum value",0) && number(d,"maximum value",digital?175:input?47:NexusAudio::SpeakerMaxLevel) &&
                number(item,"start int value",0) && number(item,"start db value",digital?uint64_t(-281857228800LL):input?uint64_t(-75698798592LL):uint64_t(-199715979264LL),64) &&
                number(item,"integer steps",digital?175:input?47:NexusAudio::SpeakerMaxLevel) && number(item,"db per step",digital || input?1610612736ULL:6442450944ULL,64) &&
                items->setObject(item) && d->setObject("range map",items);
        } else if (ok && kind==2) {
            OSString *name=OSString::withCString(input?"Built-in Microphone":"Built-in Speaker");
            ok=name && number(item,"value",input?0x696d6963:0x73706b72) && number(item,"kind",input?0x6d696372:0x73706b72) &&
                item->setObject("name",name) && items->setObject(item) && d->setObject("selectors",items) &&
                d->setObject("multi-selector",kOSBooleanFalse);
            if (name) name->release();
        }
        if (ok) ok=a->setObject(d);
        if (d) d->release();if (items) items->release();if (item) item->release();
        if (!ok) {a->release();return 0;}
    }
    return a;
}

}
bool IOAudio2Device::init(OSDictionary *d) {
    if (!IOService::init(d)) return false;
    audioLoop=0;audioGate=0;audioOwner=0;audioRunning=audioAvailable=false;
    bzero(audioBuffers,sizeof(audioBuffers));return true;
}
IOWorkLoop *IOAudio2Device::getWorkLoop() const {return audioLoop;}
IOReturn IOAudio2Device::setProperties(OSObject *properties) {
    OSDictionary *d=OSDynamicCast(OSDictionary,properties);
    OSNumber *n=d?OSDynamicCast(OSNumber,d->getObject("exclusive access owner")):0;
    if (!n || d->getCount()!=1) {IOLog("[audio] HAL unsupported properties\n");return kIOReturnUnsupported;}
    IOLog("[audio] HAL exclusive owner=%u\n",n->unsigned32BitValue());
    if (!audioClientAllowed(current_task())) return kIOReturnNotPermitted;
    return setProperty("exclusive access owner",n->unsigned32BitValue(),32)?kIOReturnSuccess:kIOReturnNoMemory;
}
bool IOAudio2Device::initAudio() {
    audioLoop=IOWorkLoop::workLoop();audioGate=IOCommandGate::commandGate(this);
    if (!audioLoop || !audioGate || audioLoop->addEventSource(audioGate)!=kIOReturnSuccess) return false;
    for (unsigned i=0;i<3;++i) {
        audioBuffers[i]=IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task,
            kIODirectionInOut|kIOMemoryKernelUserShared|kIOMemoryPhysicallyContiguous|kIOMemoryMapperNone|kIOMapInhibitCache,
            i?NexusAudio::BufferBytes:4096,0xfffff000ULL);
        if (!audioBuffers[i]) return false;
        bzero(audioBuffers[i]->getBytesNoCopy(),audioBuffers[i]->getLength());
    }
    OSArray *in=stream(true),*out=stream(false),*empty=OSArray::withCapacity(1),*control=controls();
    bool ok=in && out && empty && control && setProperty("input streams",in) && setProperty("output streams",out) &&
        setProperty("controls",control) && setProperty("data exchange blocks",empty);
    if (control) control->release();if (in) in->release();if (out) out->release();if (empty) empty->release();
    ok=ok && setProperty("device UID","Codec") && setProperty("device name","Nexus 7 Audio") &&
        setProperty("device manufacturer","ASUS / Realtek") && setProperty("transport type",0x626c746e,32) &&
        setProperty("clock domain",uint64_t(0),32) && setProperty("sample rate",uint64_t(NexusAudio::Rate)<<32,64) &&
        setProperty("io buffer frame size",NexusAudio::Frames,32) && setProperty("output latency",uint64_t(0),32) &&
        setProperty("input latency",uint64_t(0),32) && setProperty("output safety offset",256,32) &&
        setProperty("input safety offset",256,32) && setProperty("exclusive access owner",0xffffffff,32) &&
        setProperty("is private",false) && setProperty("is running",false) &&
        setProperty("wants input trap",false) && setProperty("wants output trap",false);
    audioAvailable=ok;return ok;
}
void IOAudio2Device::publishTimestamp(uint64_t sample,uint64_t host,bool reset) {
    NexusAudio::Timestamp *t=(NexusAudio::Timestamp *)audioBuffers[0]->getBytesNoCopy();
    // HAL double-reads all three 64-bit fields. Host ticks come from DMA completion.
    if (reset) ++t->seed;
    t->sample=sample;__sync_synchronize();t->host=host;__sync_synchronize();
}
IOReturn IOAudio2Device::setRunning(bool on) {
    if (!audioAvailable) return kIOReturnNotReady;
    if (audioRunning==on) return kIOReturnSuccess;
    if (on) {IOReturn r=startAudioDMA();if (r!=kIOReturnSuccess) return r;}
    else stopAudioDMA();
    audioRunning=on;setProperty("is running",on);return kIOReturnSuccess;
}
IOReturn IOAudio2Device::setControl(unsigned id,uint32_t value) {
    if (!id || id>8) return kIOReturnBadArgument;
    unsigned kind=id==7?1:id==8?0:(id-1)%3;bool input=id>3 && id<=6;
    if ((kind==0 && value>(id==8?175U:input?47U:unsigned(NexusAudio::SpeakerMaxLevel))) || (kind==1 && value>1) ||
        (kind==2 && value!=(input?0x696d6963U:0x73706b72U))) return kIOReturnBadArgument;
    IOReturn r=setAudioControl(id,(int)value);if (r!=kIOReturnSuccess) return r;
    OSArray *a=OSDynamicCast(OSArray,getProperty("controls"));
    OSDictionary *d=a?OSDynamicCast(OSDictionary,a->getObject(id-1)):0;
    // Registry collections are immutable after publication. Replace a copied
    // array and the changed dictionary; readers retain a coherent snapshot.
    OSArray *updated=a?OSArray::withArray(a):0;
    OSDictionary *control=d?OSDictionary::withDictionary(d):0;
    bool ok=updated && control && number(control,"value",value);
    if (ok) {updated->replaceObject(id-1,control);ok=setProperty("controls",updated);}
    if (control) control->release();if (updated) updated->release();
    return ok?kIOReturnSuccess:kIOReturnNoMemory;
}
void IOAudio2Device::shutdownAudio() {audioAvailable=false;}
void IOAudio2Device::free() {
    for (unsigned i=0;i<3;++i) {if (audioBuffers[i]) audioBuffers[i]->release();audioBuffers[i]=0;}
    if (audioGate) {if (audioGate->getWorkLoop()) audioLoop->removeEventSource(audioGate);audioGate->release();audioGate=0;}
    if (audioLoop) {audioLoop->release();audioLoop=0;}IOService::free();
}
IOReturn IOAudio2Device::newUserClient(task_t task,void *security,UInt32 type,IOUserClient **handler) {
    IOLog("[audio] HAL open type=%u available=%u\n",type,audioAvailable);
    if (!handler || type || !audioAvailable) return kIOReturnBadArgument;
    *handler=0;IOAudio2DeviceUserClient *c=new IOAudio2DeviceUserClient;
    if (!c) return kIOReturnNoMemory;
    if (!c->initWithTask(task,security,type)) {IOLog("[audio] HAL client init failed\n");c->release();return kIOReturnNotPermitted;}
    if (!c->attach(this)) {IOLog("[audio] HAL client attach failed\n");c->release();return kIOReturnNotPermitted;}
    if (!c->start(this)) {IOLog("[audio] HAL client start failed\n");c->detach(this);c->release();return kIOReturnExclusiveAccess;}
    *handler=c;IOLog("[audio] HAL connected\n");return kIOReturnSuccess;
}
bool IOAudio2DeviceUserClient::initWithTask(task_t task,void *security,UInt32 type) {
    device=0;notification=0;attached=false;
    return !type && audioClientAllowed(task) &&
        IOUserClient::initWithTask(task,security,type);
}
IOReturn IOAudio2DeviceUserClient::invoke(OSObject *o,void *sel,void *data,void *,void *) {
    IOAudio2Device *d=static_cast<IOAudio2Device *>(o);
    IOAudio2DeviceUserClient *c=(IOAudio2DeviceUserClient *)sel;
    if (!d->audioAvailable || (d->audioOwner && d->audioOwner!=c)) return kIOReturnExclusiveAccess;
    if (!data) {d->audioOwner=c;return kIOReturnSuccess;}
    IOExternalMethodArguments *a=(IOExternalMethodArguments *)data;
    switch (a->selector) {
        case 0:case 1:
            if (a->scalarInputCount || a->scalarOutputCount || a->structureInputSize || a->structureOutputSize) return kIOReturnBadArgument;
            return d->setRunning(a->selector==0);
        case 2:
            if (a->scalarInputCount!=2 || !a->scalarInput || a->scalarOutputCount!=1 || !a->scalarOutput ||
                a->structureInputSize || a->structureOutputSize || a->scalarInput[0]>8 || a->scalarInput[1]>0xffffffffULL) return kIOReturnBadArgument;
            {IOReturn r=d->setControl((unsigned)a->scalarInput[0],(uint32_t)a->scalarInput[1]);
             if (r==kIOReturnSuccess) a->scalarOutput[0]=a->scalarInput[1];return r;}
        case 4:
            if (a->scalarInputCount || a->scalarOutputCount || a->structureInputSize!=8 || a->structureOutputSize || !a->structureInput) return kIOReturnBadArgument;
            {uint64_t rate;memcpy(&rate,a->structureInput,8);return rate==(uint64_t(NexusAudio::Rate)<<32)?kIOReturnSuccess:kIOReturnUnsupported;}
        case 5:
            if (a->scalarInputCount!=1 || !a->scalarInput || a->scalarOutputCount || a->structureInputSize!=40 || !a->structureInput || a->structureOutputSize ||
                (a->scalarInput[0]!=1 && a->scalarInput[0]!=2)) return kIOReturnBadArgument;
            {NexusAudio::Format f;memcpy(&f,a->structureInput,sizeof(f));return NexusAudio::formatSupported(f)?kIOReturnSuccess:kIOReturnUnsupported;}
        default:return kIOReturnUnsupported;
    }
}
bool IOAudio2DeviceUserClient::start(IOService *p) {
    device=OSDynamicCast(IOAudio2Device,p);
    if (!device || !IOUserClient::start(p)) {IOLog("[audio] HAL provider cast/start failed matched=%u\n",device!=0);device=0;return false;}
    IOReturn result=device->audioGate->runAction(invoke,this);
    if (result!=kIOReturnSuccess) {IOLog("[audio] HAL claim failed=%x available=%u owned=%u\n",result,device->audioAvailable,device->audioOwner!=0);device=0;return false;}
    device->retain();attached=true;return true;
}
IOReturn IOAudio2DeviceUserClient::disconnect(OSObject *o,void *client,void *,void *,void *) {
    IOAudio2Device *d=static_cast<IOAudio2Device *>(o);
    if (d->audioOwner==client) {if (d->audioRunning) {d->stopAudioDMA();d->audioRunning=false;d->setProperty("is running",false);}d->audioOwner=0;d->setProperty("exclusive access owner",0xffffffff,32);}
    return kIOReturnSuccess;
}
IOService *IOAudio2DeviceUserClient::getService() {return device;}
IOReturn IOAudio2DeviceUserClient::clientClose() {
    if (device && attached) {device->audioGate->runAction(disconnect,this);attached=false;}
    terminate();return kIOReturnSuccess;
}
void IOAudio2DeviceUserClient::stop(IOService *p) {clientClose();IOUserClient::stop(p);}
void IOAudio2DeviceUserClient::free() {
    if (device) {if (attached) device->audioGate->runAction(disconnect,this);device->release();device=0;}
    if (notification) {releaseNotificationPort(notification);notification=0;}IOUserClient::free();
}
IOReturn IOAudio2DeviceUserClient::externalMethod(uint32_t selector,IOExternalMethodArguments *a,IOExternalMethodDispatch *,OSObject *,void *) {
    if (!device || !attached || !a) return kIOReturnNotAttached;
    IOLog("[audio] HAL request=%u in=%u/%u out=%u/%u\n",selector,a->scalarInputCount,
        (unsigned)a->structureInputSize,a->scalarOutputCount,(unsigned)a->structureOutputSize);
    a->selector=selector;IOReturn result=device->audioGate->runAction(invoke,this,a);
    if (result!=kIOReturnSuccess) IOLog("[audio] HAL selector=%u failed=%x\n",selector,result);
    return result;
}
IOReturn IOAudio2DeviceUserClient::clientMemoryForType(UInt32 type,IOOptionBits *options,IOMemoryDescriptor **memory) {
    IOLog("[audio] HAL memory=%x\n",type);
    if (!device || !attached || !device->audioAvailable || !options || !memory) return kIOReturnNotReady;
    unsigned index=type==0?0:type==NexusAudio::OutputMemory?1:type==NexusAudio::InputMemory?2:3;
    if (index==3) return kIOReturnBadArgument;
    *options=kIOMapInhibitCache | (index==2?kIOMapReadOnly:0);
    *memory=device->audioBuffers[index];(*memory)->retain();return kIOReturnSuccess;
}
IOReturn IOAudio2DeviceUserClient::registerNotificationPort(mach_port_t port,UInt32 type,UInt32) {
    if (type || !device || !attached) return kIOReturnBadArgument;
    if (notification) releaseNotificationPort(notification);notification=port;return kIOReturnSuccess;
}
