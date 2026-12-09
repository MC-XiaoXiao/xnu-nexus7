/* SPDX-License-Identifier: BSD-2-Clause
 * Source implementation of the iOS 6.1.3 CoreAudio IOAudio2Device contract.
 * This is a HAL wire interface, not a binary-compatible replacement kext.
 */
#ifndef NEXUS_IOAUDIO2_DEVICE_H
#define NEXUS_IOAUDIO2_DEVICE_H
#include <IOKit/IOService.h>
#include <IOKit/IOUserClient.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOCommandGate.h>
#include <IOKit/IOWorkLoop.h>
namespace NexusAudio {
enum {Rate=48000,Frames=8192,BytesPerFrame=4,BufferBytes=Frames*BytesPerFrame,
      OutputID=1,InputID=2,OutputMemory=0x10000001,InputMemory=0x10000002};
// RT5640's board mixer exposes 0..31; 39 is the register rescaling bias.
enum {SpeakerMaxLevel=31};
// HAL reads the first three fields and writes its output/input progress.
struct Timestamp {uint64_t sample,host,seed,inputProgress,outputProgress;};
// CoreAudio converts sample rates to unsigned 32.32 before selector 5.
struct Format {uint64_t rate;uint32_t id,flags,bytesPacket,framesPacket,bytesFrame,channels,bits;};
inline bool formatSupported(const Format &f) {
    return f.rate==(uint64_t(Rate)<<32) && f.id==0x6c70636d &&
        (f.flags & ~0x40U)==12 && f.bytesPacket==4 && f.framesPacket==1 &&
        f.bytesFrame==4 && f.channels==2 && f.bits==16;
}
}
class IOAudio2DeviceUserClient;
class IOAudio2Device : public IOService {
    OSDeclareDefaultStructors(IOAudio2Device)
    friend class IOAudio2DeviceUserClient;
protected:
    IOWorkLoop *audioLoop;
    IOCommandGate *audioGate;
    IOBufferMemoryDescriptor *audioBuffers[3];
    IOAudio2DeviceUserClient *audioOwner;
    bool audioRunning,audioAvailable;
    virtual IOReturn startAudioDMA()=0;
    virtual void stopAudioDMA()=0;
    virtual IOReturn setAudioControl(unsigned id,int value)=0;
    bool initAudio();
    void shutdownAudio();
    void publishTimestamp(uint64_t sample,uint64_t host,bool reset=false);
    IOReturn setRunning(bool value);
    IOReturn setControl(unsigned id,uint32_t value);
    virtual void free();
public:
    virtual bool init(OSDictionary *properties=0);
    virtual IOWorkLoop *getWorkLoop() const;
    virtual IOReturn setProperties(OSObject *properties);
    virtual IOReturn newUserClient(task_t task,void *security,UInt32 type,IOUserClient **handler);
};
class IOAudio2DeviceUserClient : public IOUserClient {
    OSDeclareDefaultStructors(IOAudio2DeviceUserClient)
    IOAudio2Device *device;
    mach_port_t notification;
    bool attached;
    static IOReturn invoke(OSObject *owner,void *selector,void *args,void *,void *);
    static IOReturn disconnect(OSObject *owner,void *,void *,void *,void *);
public:
    virtual bool initWithTask(task_t task,void *security,UInt32 type);
    virtual bool start(IOService *provider);
    virtual IOReturn clientClose();
    virtual IOService *getService();
    virtual void stop(IOService *provider);
    virtual void free();
    virtual IOReturn externalMethod(uint32_t selector,IOExternalMethodArguments *args,
        IOExternalMethodDispatch *dispatch=0,OSObject *target=0,void *reference=0);
    virtual IOReturn clientMemoryForType(UInt32 type,IOOptionBits *options,IOMemoryDescriptor **memory);
    virtual IOReturn registerNotificationPort(mach_port_t port,UInt32 type,UInt32 ref);
};
#endif
