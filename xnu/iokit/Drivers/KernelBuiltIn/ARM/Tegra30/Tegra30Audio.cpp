/* SPDX-License-Identifier: BSD-2-Clause */
#include "../../IOAudio2Family/IOAudio2Device.h"
#include "Tegra30AudioHardware.h"
#include "NexusAudioDiagnostics.h"
#include "Tegra30I2C5.h"
#include "Tegra30I2CGPIO.h"
#include "Tegra30GPIO.h"
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/IOLib.h>
#include <IOKit/pwr_mgt/IOPM.h>
#include <libkern/c++/OSData.h>
#include <kern/clock.h>
#include <pexpert/pexpert.h>
static const unsigned audioGPIOPins[]={2,3,4,5,83,84,180};
static const unsigned i2cGPIOPins[]={206,207};
class Tegra30Audio : public IOAudio2Device {
    OSDeclareDefaultStructors(Tegra30Audio)
    IOMemoryMap *maps[NexusAudioHW::BankCount];volatile uint32_t *banks[NexusAudioHW::BankCount];
    IOTimerEventSource *timer;
    Tegra30GPIO *gpioController;bool gpioClaimed,busGPIOClaimed;
    bool prepared,pmReady,expectedPing,stopped;
    bool clock1Saved;uint32_t originalClock1;
    uint64_t samples,lastCompletion,runBegan,startCount;
    bool tracePCM;
    uint64_t pcmNonzero,pcmHalves;unsigned pcmPeak;
    unsigned outputVolume,inputVolume,digitalVolume;bool outputMute,inputMute,digitalMute;
    static IOReturn halt(OSObject *o,void *,void *,void *,void *) {
        Tegra30Audio *s=static_cast<Tegra30Audio *>(o);
        if (s->audioRunning) s->setRunning(false);s->audioAvailable=false;return kIOReturnSuccess;
    }
    static IOReturn power(OSObject *o,void *on,void *,void *,void *) {
        Tegra30Audio *s=static_cast<Tegra30Audio *>(o);
        if (!on) {s->setRunning(false);s->audioAvailable=false;s->prepared=false;}
        else s->audioAvailable=true;return kIOReturnSuccess;
    }
    static void tick(OSObject *o,IOTimerEventSource *) {static_cast<Tegra30Audio *>(o)->poll();}
    static IOReturn selfTestStart(OSObject *o,void *,void *,void *,void *) {
        Tegra30Audio *s=static_cast<Tegra30Audio *>(o);
        s->outputMute=s->inputMute=true;return s->setRunning(true);
    }
    static IOReturn selfTestStop(OSObject *o,void *,void *,void *,void *) {
        Tegra30Audio *s=static_cast<Tegra30Audio *>(o);
        uint64_t elapsed=0;(absolutetime_to_nanoseconds)(mach_absolute_time()-s->runBegan,&elapsed);
        uint64_t expected=elapsed*NexusAudio::Rate/1000000000ULL;
        bool completed=s->samples>=NexusAudioHW::HalfFrames && s->audioRunning &&
            s->samples+NexusAudioHW::HalfFrames>=expected && s->samples<=expected+NexusAudioHW::HalfFrames;
        IOLog("[audio] DMA selftest frames=%u running=%u elapsed-us=%u expected=%u\n",unsigned(s->samples),s->audioRunning,
            unsigned(elapsed/1000),unsigned(expected));
        s->setRunning(false);s->outputMute=s->inputMute=false;
        return completed?kIOReturnSuccess:kIOReturnIOError;
    }
    void poll() {
        if (!audioRunning || !audioAvailable) return;
        uint32_t status=0,input=0;uint64_t now=mach_absolute_time();
        bool completed=NexusAudioHW::completion(*this,NexusAudioHW::OutputChannel,status);
        NexusAudioHW::completion(*this,NexusAudioHW::InputChannel,input);
        // Missing a half-buffer deadline or an unexpected phase is a hardware fault.
        uint64_t elapsed=0;(absolutetime_to_nanoseconds)(now-lastCompletion,&elapsed);
        if ((completed && bool(status&(1U<<28))!=expectedPing) || elapsed>150000000ULL ||
            !(status&(1U<<31)) || (input && !(input&(1U<<31)))) {
            IOLog("[audio] DMA fault out=%08x in=%08x completed=%u expected=%u elapsed-us=%u\n",
                status,input,completed,expectedPing,unsigned(elapsed/1000));
            setProperty("AudioDMAFault",true);setRunning(false);return;
        }
        if (completed) {
            if (tracePCM) {
                const volatile int16_t *pcm=(const volatile int16_t *)audioBuffers[1]->getBytesNoCopy();
                NexusAudio::PCMObservation observation=NexusAudio::inspectPCM(
                    pcm+(expectedPing?0:NexusAudioHW::RingBytes/4),NexusAudioHW::RingBytes/4);
                pcmNonzero+=observation.nonzero;++pcmHalves;
                if (observation.peak>pcmPeak) pcmPeak=observation.peak;
                const volatile NexusAudio::Timestamp *stamp=(const volatile NexusAudio::Timestamp *)audioBuffers[0]->getBytesNoCopy();
                setProperty("AudioHALOutputProgress",stamp->outputProgress,64);
                setProperty("AudioPCMNonzeroSamples",pcmNonzero,64);
                setProperty("AudioPCMSampledHalves",pcmHalves,64);
                setProperty("AudioPCMPeak",pcmPeak,32);
            }
            expectedPing=!expectedPing;samples+=NexusAudioHW::HalfFrames;lastCompletion=now;
            setProperty("AudioDMASampleCount",samples,64);
            if (!(samples%NexusAudio::Frames)) publishTimestamp(samples,now);
            // Repeat the same ring at the next double-buffer reload.
            IOByteCount length=0;
            write(NexusAudioHW::DMA,NexusAudioHW::channel(NexusAudioHW::OutputChannel)+0x10,
                uint32_t(audioBuffers[1]->getPhysicalSegment(0,&length)));
            write(NexusAudioHW::DMA,NexusAudioHW::channel(NexusAudioHW::InputChannel)+0x10,
                uint32_t(audioBuffers[2]->getPhysicalSegment(0,&length)));
        }
        timer->setTimeoutMS(2);
    }
    void cleanup() {
        if (stopped) return;stopped=true;
        if (audioGate && audioGate->getWorkLoop()) audioGate->runAction(halt);
        if (timer) {timer->cancelTimeout();if (timer->getWorkLoop()) audioLoop->removeEventSource(timer);timer->release();timer=0;}
        if (pmReady) {PMstop();pmReady=false;}
        if (prepared && NexusI2C5::acquire()) {NexusAudioHW::stop(*this);NexusI2C5::release();prepared=false;}
        if (clock1Saved) {
            write(NexusAudioHW::PMC,NexusAudioHW::ClockOutControl,
                (read(NexusAudioHW::PMC,NexusAudioHW::ClockOutControl)&~NexusAudioHW::Clock1Mask)|originalClock1);
            clock1Saved=false;
        }
        shutdownAudio();
        if (gpioController) {
            if (gpioClaimed) gpioController->releasePins(this,audioGPIOPins,7);
            if (busGPIOClaimed) gpioController->releasePins(NexusI2C5::gpioOwner(),i2cGPIOPins,2);
            gpioController->release();gpioController=0;gpioClaimed=busGPIOClaimed=false;
        }
        for (unsigned i=0;i<NexusAudioHW::BankCount;++i) {if (maps[i]) maps[i]->release();maps[i]=0;banks[i]=0;}
    }
protected:
    virtual IOReturn startAudioDMA() {
        IOLog("[audio] DMA start requested\n");
        pcmNonzero=pcmHalves=0;pcmPeak=0;
        if (tracePCM) {
            const volatile NexusAudio::Timestamp *stamp=(const volatile NexusAudio::Timestamp *)audioBuffers[0]->getBytesNoCopy();
            setProperty("AudioHALOutputProgressAtStart",stamp->outputProgress,64);
            setProperty("AudioHALOutputProgress",stamp->outputProgress,64);
            setProperty("AudioPCMNonzeroSamples",uint64_t(0),64);
            setProperty("AudioPCMSampledHalves",uint64_t(0),64);setProperty("AudioPCMPeak",uint64_t(0),32);
        }
        if (!NexusI2C5::acquire()) return kIOReturnNoMemory;
        if (!prepared) prepared=NexusAudioHW::prepare(*this);
        IOByteCount outLength=0,inLength=0;
        uint64_t out=audioBuffers[1]->getPhysicalSegment(0,&outLength);
        uint64_t in=audioBuffers[2]->getPhysicalSegment(0,&inLength);
        IOLog("[audio] DMA buffers out=%08x/%u in=%08x/%u prepared=%u\n",uint32_t(out),unsigned(outLength),uint32_t(in),unsigned(inLength),prepared);
        uint64_t began=mach_absolute_time();
        bool ok=prepared && NexusAudioHW::start(*this,out,outLength,in,inLength,
            uint16_t(((39-outputVolume)<<8)|(39-outputVolume)|(outputMute?0x8080:0)),
            uint16_t((inputVolume<<8)|inputVolume|(inputMute?0x8080:0)),
            uint16_t((digitalVolume<<8)|digitalVolume),digitalMute);
        if (!ok && prepared) NexusAudioHW::stop(*this);
        NexusI2C5::release();
        if (!ok) return kIOReturnIOError;
        uint64_t startElapsed=0;(absolutetime_to_nanoseconds)(mach_absolute_time()-began,&startElapsed);
        IOLog("[audio] start-us=%u out=%08x in=%08x\n",unsigned(startElapsed/1000),
            read(5,NexusAudioHW::channel(14)+4),read(5,NexusAudioHW::channel(15)+4));
        samples=0;expectedPing=true;runBegan=lastCompletion=mach_absolute_time();
        publishTimestamp(0,lastCompletion,true);setProperty("AudioDMAFault",false);
        setProperty("AudioDMASampleCount",uint64_t(0),64);
        setProperty("AudioDMAStartCount",++startCount,64);
        timer->setTimeoutMS(2);return kIOReturnSuccess;
    }
    virtual void stopAudioDMA() {
        if (timer) timer->cancelTimeout();
        if (tracePCM) {
            const volatile NexusAudio::Timestamp *stamp=(const volatile NexusAudio::Timestamp *)audioBuffers[0]->getBytesNoCopy();
            setProperty("AudioHALOutputProgress",stamp->outputProgress,64);
            IOLog("[audio] PCM observed halves=%u nonzero=%u peak=%u HAL-output=%u frames=%u\n",
                unsigned(pcmHalves),unsigned(pcmNonzero),pcmPeak,unsigned(stamp->outputProgress),unsigned(samples));
        }
        if (prepared && NexusI2C5::acquire()) {NexusAudioHW::stop(*this);NexusI2C5::release();}
        // DMA must have stopped before a descriptor can be destroyed.
        for (unsigned n=14;n<=15;++n)
            NexusAudioHW::wait(*this,NexusAudioHW::DMA,NexusAudioHW::channel(n)+4,1U<<31,0,1000);
    }
    virtual IOReturn setAudioControl(unsigned id,int value) {
        IOLog("[audio] control id=%u value=%d\n",id,value);
        if (id==3 || id==6) return kIOReturnSuccess;
        if (!NexusI2C5::acquire()) return kIOReturnNoMemory;
        unsigned ov=id==1?unsigned(value):outputVolume,iv=id==4?unsigned(value):inputVolume;
        unsigned dv=id==8?unsigned(value):digitalVolume;bool dm=id==7?value!=0:digitalMute;
        bool om=id==2?value!=0:outputMute,im=id==5?value!=0:inputMute;
        uint16_t out=uint16_t(((39-ov)<<8)|(39-ov)|((om || !audioRunning)?0x8080:0));
        uint16_t in=uint16_t((iv<<8)|iv|(im?0x8080:0));
        if (!prepared) prepared=NexusAudioHW::prepare(*this);
        bool ok=prepared && NexusAudioHW::codec(*this,1,out) && NexusAudioHW::codec(*this,0x1c,in) &&
            NexusAudioHW::codec(*this,0x19,uint16_t((dv<<8)|dv)) &&
            NexusAudioHW::codec(*this,0x2a,uint16_t(0x1414|(dm?0x4040:0)));
        NexusI2C5::release();
        if (!ok) return kIOReturnIOError;
        outputVolume=ov;inputVolume=iv;outputMute=om;inputMute=im;digitalVolume=dv;digitalMute=dm;return kIOReturnSuccess;
    }
public:
    virtual bool init(OSDictionary *d=0) {
        if (!IOAudio2Device::init(d)) return false;
        bzero(maps,sizeof(maps));bzero(banks,sizeof(banks));timer=0;
        gpioController=0;gpioClaimed=busGPIOClaimed=false;
        clock1Saved=false;originalClock1=0;
        tracePCM=false;pcmNonzero=pcmHalves=0;pcmPeak=0;
        prepared=pmReady=stopped=false;expectedPing=true;samples=lastCompletion=runBegan=startCount=0;outputVolume=29;inputVolume=47;digitalVolume=175;outputMute=inputMute=digitalMute=false;return true;
    }
    virtual bool start(IOService *provider) {
        if (!IOService::start(provider)) return false;
        const uint32_t ranges[]={0x7000d000,0x100,0x60006000,0x1000,0x6000d000,0x1000,
            0x70003000,0x400,0x70080000,0x1000,0x6000a000,0x2000,0x7000e400,0x400};
        const char profile[]="asus,grouper-rt5640-i2s1";
        OSData *reg=OSDynamicCast(OSData,provider->getProperty("reg"));
        OSData *p=OSDynamicCast(OSData,provider->getProperty("AudioProfile"));
        if (!reg || reg->getLength()!=sizeof(ranges) || memcmp(reg->getBytesNoCopy(),ranges,sizeof(ranges)) ||
            !p || p->getLength()!=sizeof(profile) || memcmp(p->getBytesNoCopy(),profile,sizeof(profile))) return false;
        gpioController=Tegra30GPIO::copyController();
        if (!gpioController) {cleanup();return false;}
        busGPIOClaimed=gpioController->claim(NexusI2C5::gpioOwner(),i2cGPIOPins,2);
        gpioClaimed=gpioController->claim(this,audioGPIOPins,7);
        if (!busGPIOClaimed || !gpioClaimed) {cleanup();return false;}
        for (unsigned i=0;i<NexusAudioHW::BankCount;++i) {
            if (i==NexusAudioHW::GPIO) continue; // mapped once by the GPIO provider
            maps[i]=provider->mapDeviceMemoryWithIndex(i,kIOMapInhibitCache);
            if (!maps[i] || maps[i]->getLength()<ranges[i*2+1] || !maps[i]->getAddress()) {cleanup();return false;}
            banks[i]=(volatile uint32_t *)maps[i]->getAddress();
        }
        originalClock1=read(NexusAudioHW::PMC,NexusAudioHW::ClockOutControl)&NexusAudioHW::Clock1Mask;
        clock1Saved=true;
        if (!initAudio()) {cleanup();return false;}
        timer=IOTimerEventSource::timerEventSource(this,tick);
        if (!timer || audioLoop->addEventSource(timer)!=kIOReturnSuccess) {cleanup();return false;}
        if (!NexusI2C5::acquire()) {cleanup();return false;}
        prepared=NexusAudioHW::prepare(*this);
        IOLog("[audio] RT5640 prepare=%u PLLA=%08x\n",prepared,read(1,0xb0));
        IOLog("[audio] PMC CLK1_OUT=%08x (EXTERN1/MCLK mask=%02x)\n",
            read(NexusAudioHW::PMC,NexusAudioHW::ClockOutControl),NexusAudioHW::Clock1Extern1);
        if (!prepared) {
            uint8_t bytes[2]={0,0};uint32_t error=0;
            bool response=NexusI2C5::readRegister(*this,0x1c,0xff,bytes,2,&error);
            IOLog("[audio] ID response=%u bytes=%02x:%02x I2C error=%08x config=%08x clock=%08x\n",
                response,bytes[0],bytes[1],error,read(0,0),read(1,0x128));
        }
        if (prepared) NexusAudioHW::stop(*this);
        NexusI2C5::release();if (!prepared) {cleanup();return false;}
        int trace=0;PE_parse_boot_argn("nexus7_audio_trace",&trace,sizeof(trace));tracePCM=trace!=0;
        setProperty("AudioPCMTraceEnabled",tracePCM);
        setProperty("AudioDriverRevision","grouper-mclk-depop-20261020");
        setProperty("AudioMCLKControl",read(NexusAudioHW::PMC,NexusAudioHW::ClockOutControl),32);
        int test=0;PE_parse_boot_argn("nexus7_audio_selftest",&test,sizeof(test));
        if (test) {
            IOReturn result=audioGate->runAction(selfTestStart);
            if (result==kIOReturnSuccess) {IOSleep(250);result=audioGate->runAction(selfTestStop);}
            IOLog("[audio] DMA selftest result=%x\n",result);
            if (result!=kIOReturnSuccess) {cleanup();return false;}
        }
        static IOPMPowerState states[2]={{1,0,0,0,0,0,0,0,0,0,0,0},{1,kIOPMDeviceUsable,kIOPMPowerOn,kIOPMPowerOn,0,0,0,0,0,0,0,0}};
        PMinit();pmReady=true;if (registerPowerDriver(this,states,2)!=kIOReturnSuccess) {cleanup();return false;}
        provider->joinPMtree(this);setProperty("I2CTransport",NexusI2C5::gpioTransport()?"GPIO open-drain":"Tegra packet");registerService();IOLog("[audio] Codec online: 48kHz stereo PCM16, I2C=%s\n",NexusI2C5::gpioTransport()?"GPIO":"packet");return true;
    }
    virtual IOReturn setPowerState(unsigned long state,IOService *) {
        if (audioGate) audioGate->runAction(power,state?(void *)1:0);return IOPMAckImplied;
    }
    virtual void stop(IOService *p) {cleanup();IOService::stop(p);}
    virtual void free() {cleanup();IOAudio2Device::free();}
    uint32_t read(unsigned bank,unsigned offset) {
        if (bank==NexusAudioHW::GPIO) return gpioController->readRegister(offset);
        uint32_t value=banks[bank][offset/4];NexusI2C5::mmioBarrier();return value;
    }
    void write(unsigned bank,unsigned offset,uint32_t value) {
        if (bank==NexusAudioHW::GPIO) {
            const void *owner=(offset&~0xffU)==0x600?NexusI2C5::gpioOwner():this;
            if (!gpioController->writeMasked(owner,offset,value)) IOLog("[audio] rejected GPIO write %x\n",offset);
            return;
        }
        NexusI2C5::mmioBarrier();banks[bank][offset/4]=value;NexusI2C5::mmioBarrier();
    }
    void delayUS(unsigned us) {IODelay(us);}
};
OSDefineMetaClassAndStructors(Tegra30Audio,IOAudio2Device)
