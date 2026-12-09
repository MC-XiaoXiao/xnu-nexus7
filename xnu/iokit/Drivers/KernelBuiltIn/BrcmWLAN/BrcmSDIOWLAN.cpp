/* SPDX-License-Identifier: BSD-2-Clause
 * BCM4330 FullMAC controller using Apple's network controller/interface,
 * work loop, gated output queue and BSD Apple80211 control boundary.
 */
#include "../IO80211Family/IO80211Controller.h"
#include "BrcmSDIOBus.h"
#include "BrcmWLANScan.h"
#include "BrcmWLANJoin.h"
#include "BrcmFirmware.h"
#include <IOKit/network/IOEthernetInterface.h>
#include <IOKit/network/IOGatedOutputQueue.h>
#include <IOKit/network/IONetworkMedium.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/IOCommandGate.h>
extern "C" {
#include <sys/errno.h>
#include <sys/systm.h>
#include <sys/kern_event.h>
#include <sys/kpi_mbuf.h>
int kev_post_msg(struct kev_msg *);
}
using namespace BrcmSDIO;

class BrcmSDIOWLAN : public IO80211Controller {
    OSDeclareDefaultStructors(BrcmSDIOWLAN)
    IOSDIOHostController *host;BrcmSDIOBus bus;
    IOWorkLoop *loop;IOCommandGate *wirelessGate;IOTimerEventSource *timer;
    IONetworkInterface *interface;const IONetworkMedium *medium;
    IOEthernetAddress mac;bool opened,enabled,associated,secured,scanning,scanReady,stopping,transportOnline;
    unsigned authUpper,authLower,associationResult,scanCount,scanIndex,joinAttempts,joinSuccesses,disassociateRequests;
    BrcmWLAN::ScanRecord scans[32];
    UInt8 ssid[32],bssid[6],scratch[MaxFrame],packet[1514];unsigned ssidLength;
    uint64_t scanDeadline,joinDeadline,linkRetryDeadline;
    bool linkEventPending,linkRSSIValid,linkInvoluntary;
    int32_t linkRSSI;unsigned linkGeneration,linkReason,linkSubreason;
    struct Call {bool set;Apple80211::Request *request;UInt8 *payload;int error;};
    static uint64_t now();
    int iovar(bool,const char *,void *,unsigned);
    int integer(unsigned,unsigned);
    int variable(const char *,unsigned);
    bool bootFirmware();
    void powerOff();
    void link(bool,bool involuntary=false,unsigned reason=0,unsigned subreason=0);
    void notifyLink();
    void notify(unsigned,const void *data=0,unsigned length=0);
    void service();
    int scan(const UInt8 *,unsigned);
    int collectScan();
    int joinStep(const char *,int);
    int associate(const UInt8 *,unsigned);
    int request(bool,Apple80211::Request &,UInt8 *);
    static void input(void *,const UInt8 *,unsigned,bool);
    static void tick(OSObject *o,IOTimerEventSource *){static_cast<BrcmSDIOWLAN *>(o)->service();}
    static IOReturn action(OSObject *,void *,void *,void *,void *);
    void cleanup();
protected:
    virtual IOOutputQueue *createOutputQueue(){return IOGatedOutputQueue::withTarget(this,loop);}
public:
    virtual bool init(OSDictionary *p=0);
    virtual bool start(IOService *p);
    virtual void stop(IOService *p);
    virtual void free();
    virtual IOWorkLoop *getWorkLoop() const{return loop;}
    virtual IOReturn getHardwareAddress(IOEthernetAddress *a){if(!a)return kIOReturnBadArgument;*a=mac;return kIOReturnSuccess;}
    virtual IOReturn enable(IONetworkInterface *){return wirelessGate->runAction(action,(void *)1);}
    virtual IOReturn disable(IONetworkInterface *){return wirelessGate->runAction(action,(void *)2);}
    virtual IOReturn setMulticastMode(bool on){return wirelessGate->runAction(action,(void *)3,(void *)(uintptr_t)on);}
    virtual IOReturn setMulticastList(IOEthernetAddress *,UInt32){return setMulticastMode(true);}
    virtual IOReturn setPromiscuousMode(bool on){return wirelessGate->runAction(action,(void *)4,(void *)(uintptr_t)on);}
    virtual IOReturn selectMedium(const IONetworkMedium *m){return m==medium && setCurrentMedium(m)?kIOReturnSuccess:kIOReturnUnsupported;}
    virtual UInt32 outputPacket(mbuf_t,void *);
    virtual int wirelessRequest(bool set,Apple80211::Request &r,void *payload) {
        Call call={set,&r,(UInt8 *)payload,ENXIO};
        if(wirelessGate)wirelessGate->runAction(action,(void *)5,&call);
        if(call.error && host) {
            host->setProperty("WLANLast80211ErrorType",(UInt64)r.type,32);
            host->setProperty("WLANLast80211Error",(UInt64)(UInt32)call.error,32);
        }
        return call.error;
    }
};
OSDefineMetaClassAndStructors(BrcmSDIOWLAN,IO80211Controller)
#include <kern/clock.h>
uint64_t BrcmSDIOWLAN::now(){AbsoluteTime a;uint64_t n;clock_get_uptime(&a);absolutetime_to_nanoseconds(a,&n);return n;}

bool BrcmSDIOWLAN::init(OSDictionary *p) {
    if(!IO80211Controller::init(p))return false;
    host=0;loop=0;wirelessGate=0;timer=0;interface=0;medium=0;
    opened=enabled=associated=secured=scanning=scanReady=stopping=transportOnline=false;
    authUpper=256;authLower=1;associationResult=0;scanCount=scanIndex=ssidLength=joinAttempts=joinSuccesses=disassociateRequests=0;scanDeadline=joinDeadline=0;
    linkEventPending=linkRSSIValid=linkInvoluntary=false;linkRSSI=0;linkGeneration=linkReason=linkSubreason=0;linkRetryDeadline=0;
    bzero(&mac,sizeof(mac));bzero(ssid,sizeof(ssid));bzero(bssid,sizeof(bssid));
    bzero(scratch,sizeof(scratch));bzero(packet,sizeof(packet));bzero(scans,sizeof(scans));
    loop=IOWorkLoop::workLoop();return loop!=0;
}
int BrcmSDIOWLAN::iovar(bool set,const char *name,void *data,unsigned size) {
    unsigned length=strlen(name)+1;if(length>64 || size>MaxFrame-HeaderSize-CDCSize-length)return EINVAL;
    bzero(scratch,length+size);bcopy(name,scratch,length);if(set && size)bcopy(data,scratch+length,size);
    unsigned actual=0;int error=bus.control(set?263:262,set,scratch,length+size,&actual);
    if(!error && !set){if(actual<size)return EIO;bcopy(scratch,data,size);}bzero(scratch,length+size);return error;
}
int BrcmSDIOWLAN::integer(unsigned command,unsigned value){UInt8 data[4];put32(data,value);return bus.control(command,true,data,4);}
int BrcmSDIOWLAN::variable(const char *name,unsigned value){UInt8 data[4];put32(data,value);return iovar(true,name,data,4);}
bool BrcmSDIOWLAN::bootFirmware() {
    const BrcmWLAN::Firmware &fw=BrcmWLAN::firmware;
    if(!bus.start(host,fw.bytes,fw.size,fw.nvram,fw.nvramSize))return false;
    bus.input=input;bus.context=this;
    UInt8 events[16];bzero(events,sizeof(events));
    const unsigned wanted[]={0,3,5,6,7,11,12,16,26,46};
    for(unsigned i=0;i<sizeof(wanted)/sizeof(wanted[0]);++i)events[wanted[i]/8]|=1U<<(wanted[i]%8);
    UInt8 version[4]={0,0,0,0};unsigned actual=0;int error=0;
    const char *stage="ioctl-version";
    if((error=bus.control(1,false,version,4,&actual)) || actual<4 || le32(version)!=1)goto failed;
    host->setProperty("WLANIOCTLVersion",(UInt64)le32(version),32);
    stage="mac-address";
    if((error=iovar(false,"cur_etheraddr",mac.bytes,6)) || (mac.bytes[0]&1) ||
       (!mac.bytes[0] && !mac.bytes[1] && !mac.bytes[2] && !mac.bytes[3] && !mac.bytes[4] && !mac.bytes[5]))goto failed;
    stage="infrastructure";if((error=integer(20,1)))goto failed;
    stage="open-authentication";if((error=integer(22,0)))goto failed;
    stage="encryption";if((error=integer(134,0)))goto failed;
    stage="authentication";if((error=integer(165,0)))goto failed;
    stage="power-management";if((error=integer(86,0)))goto failed;
    stage="event-mask";if((error=iovar(true,"event_msgs",events,sizeof(events))))goto failed;
    stage="radio-up";if((error=integer(2,0)))goto failed;
    // Firmware names directions from the device's perspective: its TX is our
    // RX. Disable device-to-host aggregation for individual SDPCM frames.
    stage="rx-aggregation";if((error=variable("bus:txglom",0)))goto failed;
    transportOnline=true;setProperty("IO80211TransportFault",false);
    host->setProperty("WLANControllerStage","ready");
    return true;
failed:
    host->setProperty("WLANControllerStage",stage);
    host->setProperty("WLANControllerError",(UInt64)(UInt32)error,32);
    host->setProperty("WLANControllerVersion",(UInt64)le32(version),32);
    host->setProperty("WLANControllerReplyBytes",(UInt64)actual,32);
    bus.stop();return false;
}
bool BrcmSDIOWLAN::start(IOService *p) {
    host=OSDynamicCast(IOSDIOHostController,p);
    if(!host || !BrcmWLAN::firmware.size || !BrcmWLAN::firmware.nvramSize) {
        IOLog("[BrcmSDIOWLAN] firmware and board NVRAM payload required\n");return false;
    }
    if(!IO80211Controller::start(p))return false;
    if(!host->open(this))return false;opened=true;
    wirelessGate=IOCommandGate::commandGate(this);
    timer=IOTimerEventSource::timerEventSource(this,tick);
    if(!wirelessGate || !timer || loop->addEventSource(wirelessGate)!=kIOReturnSuccess ||
       loop->addEventSource(timer)!=kIOReturnSuccess || !bootFirmware()){cleanup();return false;}
    OSDictionary *media=OSDictionary::withCapacity(1);
    IONetworkMedium *m=IONetworkMedium::medium(kIOMediumIEEE80211Auto,0);
    bool ok=media && m && IONetworkMedium::addMedium(media,m) && publishMediumDictionary(media);
    if(ok)medium=IONetworkMedium::getMediumWithType(getMediumDictionary(),kIOMediumIEEE80211Auto);
    if(m)m->release();if(media)media->release();
    setProperty("IONetworkRootType","airport");
    if(!ok || !medium || !getOutputQueue() || !setCurrentMedium(medium) || !attachInterface(&interface,false)){cleanup();return false;}
    setProperty("IO80211HardwareVersion","BCM4330 SDIO");
    setProperty("IO80211CountryCode","XY");setProperty("IO80211PowerState",(UInt64)1,32);
    getOutputQueue()->setCapacity(256);setLinkStatus(kIONetworkLinkValid,medium);
    interface->registerService();registerService();timer->setTimeoutMS(10);return true;
}
void BrcmSDIOWLAN::cleanup() {
    stopping=true;
    if(timer){timer->cancelTimeout();timer->disable();if(loop)loop->removeEventSource(timer);timer->release();timer=0;}
    if(interface){detachInterface(interface);interface=0;}
    bus.stop();transportOnline=false;if(opened && host){host->close(this);opened=false;}
    if(wirelessGate){if(loop)loop->removeEventSource(wirelessGate);wirelessGate->release();wirelessGate=0;}
    host=0;bzero(scratch,sizeof(scratch));bzero(packet,sizeof(packet));
}
void BrcmSDIOWLAN::stop(IOService *p) {
    if(wirelessGate)wirelessGate->runAction(action,(void *)6);
    cleanup();IO80211Controller::stop(p);
}
void BrcmSDIOWLAN::free(){cleanup();IO80211Controller::free();if(loop){loop->release();loop=0;}}
void BrcmSDIOWLAN::powerOff() {
    link(false);scanning=scanReady=false;scanDeadline=joinDeadline=0;
    getOutputQueue()->stop();getOutputQueue()->flush();bus.stop();transportOnline=false;
    associationResult=0;ssidLength=0;secured=false;authLower=1;authUpper=256;
    setProperty("IO80211PowerState",(UInt64)0,32);notify(1);
}
void BrcmSDIOWLAN::link(bool up,bool involuntary,unsigned reason,unsigned subreason) {
    if(associated==up)return;associated=up;
    linkEventPending=true;++linkGeneration;linkRetryDeadline=0;linkInvoluntary=involuntary;linkReason=reason;linkSubreason=subreason;
    host->setProperty(up?"WLANLastLinkUpUptimeMS":"WLANLastLinkDownUptimeMS",(UInt64)(now()/1000000ULL),64);
    if(up)host->setProperty("WLANJoinSuccesses",(UInt64)++joinSuccesses,32);
    setLinkStatus(kIONetworkLinkValid|(up?kIONetworkLinkActive:0),medium);
    setProperty("IO80211LinkState",(UInt64)(up?1:0),32);
    if(up){associationResult=1;joinDeadline=0;if(enabled)getOutputQueue()->start();notify(9);notify(3);}
    else {getOutputQueue()->stop();bzero(bssid,sizeof(bssid));}
}
void BrcmSDIOWLAN::notifyLink() {
    if(!linkEventPending)return;
    if(associated) {
        if(now()<linkRetryDeadline)return;
        // Run after poll returns: a synchronous firmware control request in
        // its receive callback would recursively use the SDIO receive path.
        // ARM32 scb_val_t is 12 bytes: int32 value, MAC[6], tail padding[2].
        unsigned generation=linkGeneration;UInt8 value[12];bzero(value,sizeof(value));
        int error=bus.control(127,false,value,sizeof(value));
        if(generation!=linkGeneration)return;
        if(error){linkRetryDeadline=now()+250000000ULL;return;}
        linkRSSI=(int32_t)le32(value);linkRSSIValid=true;
    }
    if(linkRSSIValid) {
        UInt8 data[sizeof(Apple80211::LinkChangedData)];bzero(data,sizeof(data));
        put32(data,associated?0:1);put32(data+4,(uint32_t)linkRSSI);
        if(!associated){put32(data+8,linkInvoluntary?1:0);put32(data+12,linkReason);put32(data+16,linkSubreason);}
        notify(4,data,sizeof(data));
    }
    // A link that vanished before its first signal read was never published
    // as up. Later successful joins provide their own measured notification.
    linkEventPending=false;
}
void BrcmSDIOWLAN::notify(unsigned event,const void *data,unsigned length) {
    if(!interface || !interface->getIfnet())return;
    char name[16];bzero(name,sizeof(name));snprintf(name,sizeof(name),"%s%u",interface->getNamePrefix(),interface->getUnitNumber());
    struct kev_msg message;bzero(&message,sizeof(message));
    message.vendor_code=1;message.kev_class=6;message.kev_subclass=1;message.event_code=event;
    message.dv[0].data_ptr=name;message.dv[0].data_length=sizeof(name);
    if(length){message.dv[1].data_ptr=(void *)data;message.dv[1].data_length=length;}
    kev_post_msg(&message);
}
void BrcmSDIOWLAN::input(void *context,const UInt8 *data,unsigned size,bool eventFrame) {
    BrcmSDIOWLAN *self=(BrcmSDIOWLAN *)context;
    if(eventFrame) {
        FirmwareEvent e;if(!event(data,size,e))return;
        if(e.type!=26) {
            self->host->setProperty("WLANJoinEventType",(UInt64)e.type,32);
            self->host->setProperty("WLANJoinEventStatus",(UInt64)e.status,32);
            self->host->setProperty("WLANJoinEventReason",(UInt64)e.reason,32);
            self->host->setProperty("WLANJoinEventFlags",(UInt64)e.flags,32);
            IOLog("[wifi] event type=%u status=%u reason=%u flags=%x\n",e.type,e.status,e.reason,e.flags);
        }
        if(e.type==26 && self->scanning){self->scanning=false;self->scanReady=true;self->scanDeadline=0;}
        else if(e.type==0) {
            if(!self->joinDeadline && !self->associated)return;
            if(e.status){self->associationResult=2;self->joinDeadline=0;self->link(false);self->notify(9);}
            else {bcopy(e.address,self->bssid,6);if(!self->secured)self->link(true);}
        }else if(e.type==16) {
            if(!(e.flags&1))self->link(false,true,e.reason==1?1:e.reason==2?2:0,e.reason);
            else if(self->joinDeadline || self->associated){bcopy(e.address,self->bssid,6);if(!self->secured)self->link(true);}
        }else if(e.type==46 && self->secured) {
            if(e.status==6 && (self->joinDeadline || self->associated))self->link(true);
            else if((e.status==7 || e.status==0) && (self->joinDeadline || self->associated)){self->associationResult=2;self->joinDeadline=0;self->link(false);self->notify(9);}
        }else if(e.type==5 || e.type==6 || e.type==11 || e.type==12)
            self->link(false,e.type==6 || e.type==12,2,e.reason);
        return;
    }
    if(!self->interface || !self->enabled || !self->associated || size<14 || size>1514)return;
    mbuf_t m=self->allocatePacket(size);if(!m)return;
    if(mbuf_copyback(m,0,size,data,MBUF_DONTWAIT)){self->freePacket(m);return;}
    self->interface->inputPacket(m,size);
}
void BrcmSDIOWLAN::service() {
    if(stopping)return;
    if(transportOnline && (!bus.ready() || !bus.poll())){powerOff();setProperty("IO80211TransportFault",true);}
    if(scanReady && bus.ready()){scanReady=false;collectScan();notify(10);}
    if(scanning && now()>scanDeadline){scanning=false;scanCount=scanIndex=0;notify(10);}
    if(joinDeadline && now()>joinDeadline){joinDeadline=0;associationResult=2;joinStep("join-timeout",ETIMEDOUT);link(false);notify(9);}
    notifyLink();
    if(enabled && associated && bus.canTransmit())getOutputQueue()->service();
    if(timer)timer->setTimeoutMS(10);
}
UInt32 BrcmSDIOWLAN::outputPacket(mbuf_t m,void *) {
    if(!enabled || !associated || !bus.ready()){freePacket(m);return kIOOutputStatusDropped;}
    if(!bus.canTransmit())return (kIOOutputStatusRetry|kIOOutputCommandStall);
    unsigned size=mbuf_pkthdr_len(m);
    bool ok=size>=14 && size<=sizeof(packet) && !mbuf_copydata(m,0,size,packet) && bus.transmit(packet,size);
    freePacket(m);return ok?kIOOutputStatusAccepted:kIOOutputStatusDropped;
}
IOReturn BrcmSDIOWLAN::action(OSObject *o,void *op,void *a,void *,void *) {
    BrcmSDIOWLAN *self=(BrcmSDIOWLAN *)o;int error=0;
    if((uintptr_t)op==5){Call &call=*(Call *)a;call.error=self->request(call.set,*call.request,call.payload);return kIOReturnSuccess;}
    if(self->stopping)return kIOReturnNotReady;
    switch((uintptr_t)op) {
    case 1:self->enabled=true;self->host->setProperty("WLANInterfaceEnabled",true);if(self->associated)self->getOutputQueue()->start();break;
    case 2:self->enabled=false;self->host->setProperty("WLANInterfaceEnabled",false);self->getOutputQueue()->stop();self->getOutputQueue()->flush();break;
    case 3:error=self->variable("allmulti",(uintptr_t)a!=0);break;
    case 4:error=self->integer(10,(uintptr_t)a!=0);break;
    case 6:self->powerOff();self->stopping=true;break;
    default:return kIOReturnBadArgument;
    }return error?kIOReturnIOError:kIOReturnSuccess;
}

int BrcmSDIOWLAN::scan(const UInt8 *p,unsigned size) {
    if(scanning || scanReady || joinDeadline)return EBUSY;
    if(size!=2452 || le32(p)!=1)return EINVAL;
    unsigned nameLength=le32(p+16),channels=le32(p+68);
    if(nameLength>32 || channels>128)return EINVAL;
    // Multiple directed SSIDs require a separate scan scheduler; reject them.
    if(le32(p+1616))return ENOTSUP;
    UInt8 parameters[64+128*2];bzero(parameters,sizeof(parameters));put32(parameters,nameLength);
    bcopy(p+20,parameters+4,nameLength);bool directed=false;
    for(unsigned i=0;i<6;++i)if(p[8+i])directed=true;
    if(directed)bcopy(p+8,parameters+36,6);else memset(parameters+36,255,6);
    parameters[42]=2; // firmware: any BSS type
    unsigned type=le32(p+52);if(type!=1 && type!=2)return ENOTSUP;
    parameters[43]=type==2?1:0; // firmware passive flag
    for(unsigned i=0;i<4;++i)put32(parameters+44+i*4,0xffffffff);
    put32(parameters+60,channels);
    for(unsigned i=0;i<channels;++i) {
        unsigned channel=le32(p+72+i*12+4);if(!channel || channel>14)return ENOTSUP;
        put16(parameters+64+i*2,channel);
    }
    scanCount=scanIndex=0;
    int error=bus.control(50,true,parameters,64+channels*2);
    if(!error){scanning=true;scanDeadline=now()+15000000000ULL;}return error;
}
int BrcmSDIOWLAN::collectScan() {
    unsigned capacity=MaxControl;UInt8 *results=(UInt8 *)IOMalloc(capacity);
    if(!results)return ENOMEM;bzero(results,capacity);put32(results,capacity);
    unsigned actual=0;int error=bus.control(51,false,results,capacity,&actual);
    host->setProperty("WLANScanReplyBytes",(UInt64)actual,32);
    if(!error && actual>=12) {
        host->setProperty("WLANScanVersion",(UInt64)le32(results+4),32);
        host->setProperty("WLANScanFirmwareCount",(UInt64)le32(results+8),32);
    }
    scanCount=scanIndex=0;
    if(!error) {
        if(actual<12 || le32(results)<12 || le32(results)>actual || le32(results+4)!=109)error=EIO;
        else {
            unsigned count=le32(results+8),offset=12,used;
            if(count>256)error=EOVERFLOW;
            for(unsigned i=0;!error && i<count;++i) {
                BrcmWLAN::ScanRecord temporary;
                if(!BrcmWLAN::scanRecord(results+offset,le32(results)-offset,temporary,used)){error=EIO;break;}
                if(scanCount<32)scans[scanCount++]=temporary;
                offset+=used;if(offset>le32(results)){error=EIO;break;}
            }
        }
    }IOFree(results,capacity);if(error)scanCount=0;
    host->setProperty("WLANScanCount",(UInt64)scanCount,32);
    host->setProperty("WLANScanError",(UInt64)(UInt32)error,32);
    return error;
}
int BrcmSDIOWLAN::joinStep(const char *stage,int error) {
    host->setProperty("WLANJoinStage",stage);
    host->setProperty("WLANJoinError",(UInt64)(UInt32)error,32);
    IOLog("[wifi] join attempt=%u stage=%s error=%d\n",joinAttempts,stage,error);
    return error;
}
int BrcmSDIOWLAN::associate(const UInt8 *p,unsigned size) {
    host->setProperty("WLANJoinAttempts",(UInt64)++joinAttempts,32);
    if(size!=416 || le32(p)!=1)return joinStep("request-layout",EINVAL);
    unsigned mode=le16(p+4),lower=le16(p+6),upper=le16(p+8),nameLength=le32(p+12),ieLength=le16(p+156);
    // Only non-secret metadata is diagnostic. Never publish the PMK or payload.
    host->setProperty("WLANJoinAuthUpper",(UInt64)upper,32);
    host->setProperty("WLANJoinKeyLength",(UInt64)le32(p+60),32);
    host->setProperty("WLANJoinKeyCipher",(UInt64)le32(p+64),32);
    host->setProperty("WLANJoinIELength",(UInt64)ieLength,32);
    IOLog("[wifi] join mode=%u lower=%u upper=%u key-version=%u key-length=%u cipher=%u ie-length=%u\n",
        mode,lower,upper,le32(p+56),le32(p+60),le32(p+64),ieLength);
    if(mode!=2 || lower!=1 || !nameLength || nameLength>32 || ieLength>257)return joinStep("request-parameters",ENOTSUP);
    bool secure=upper==8;
    if(upper!=8 && upper!=256 && upper!=0)return joinStep("authentication-mode",ENOTSUP);
    if(secure && (le32(p+56)!=1 || le32(p+60)!=32 || le32(p+64)!=6 || !BrcmWLAN::wpa2PSK(p+158,ieLength)))return joinStep("security-parameters",ENOTSUP);
    if(!secure && (ieLength || le32(p+60) || le32(p+64)))return joinStep("open-security-parameters",ENOTSUP);
    // A failed security operation never proceeds to WLC_SET_SSID.
    link(false);notifyLink();linkRSSIValid=false;joinDeadline=0;associationResult=0;secured=secure;authLower=lower;authUpper=upper;
    int error=joinStep("disassociate",integer(52,0));if(error)return error;
    if((error=joinStep("open-authentication",integer(22,0))) ||
       (error=joinStep("encryption",integer(134,secure?4:0))) ||
       (error=joinStep("wpa-authentication",integer(165,secure?0x80:0))) ||
       (error=joinStep("firmware-supplicant",variable("sup_wpa",secure?1:0))))return error;
    if(secure) {
        UInt8 pmk[68];bzero(pmk,sizeof(pmk));put16(pmk,32);bcopy(p+72,pmk+4,32);
        error=bus.control(268,true,pmk,sizeof(pmk));bzero(pmk,sizeof(pmk));
        if((error=joinStep("pmk",error)))return error;
        if((error=joinStep("rsn-ie",iovar(true,"wpaie",const_cast<UInt8 *>(p+158),ieLength))))return error;
    }else {UInt8 empty=0;if((error=joinStep("rsn-ie",iovar(true,"wpaie",&empty,0))))return error;}
    UInt8 target[6],join[72];unsigned channel=0,joinBytes=0;
    bool directed=false,broadcast=true;for(unsigned i=0;i<6;++i){if(p[48+i])directed=true;if(p[48+i]!=255)broadcast=false;}
    if(broadcast)directed=false;
    if(directed)bcopy(p+48,target,6);else memset(target,255,6);
    for(unsigned i=0;i<scanCount;++i) {
        const UInt8 *record=scans[i].result;
        if(record[92]!=nameLength || memcmp(record+93,p+16,nameLength) ||
           (directed && memcmp(record+24,target,6)))continue;
        unsigned candidate=le32(record+8);if(candidate && candidate<=14){channel=candidate;break;}
    }
    host->setProperty("WLANJoinChannel",(UInt64)channel,32);
    host->setProperty("WLANJoinSSIDLength",(UInt64)nameLength,32);
    char address[18];const char hex[]="0123456789abcdef";
    for(unsigned i=0;i<6;++i){address[i*3]=hex[target[i]>>4];address[i*3+1]=hex[target[i]&15];address[i*3+2]=':';}address[17]=0;
    host->setProperty("WLANJoinBSSID",address);
    if(!BrcmWLAN::joinParameters(p+16,nameLength,target,channel,true,join,sizeof(join),joinBytes))
        return joinStep("join-parameters",EINVAL);
    ssidLength=nameLength;bcopy(p+16,ssid,nameLength);joinDeadline=now()+15000000000ULL;
    error=iovar(true,"join",join,joinBytes);
    // The original driver falls back only for BCME_UNSUPPORTED. Other firmware
    // failures remain failures; no second association is silently attempted.
    if(error && bus.lastFirmwareStatus()==-23) {
        BrcmWLAN::joinParameters(p+16,nameLength,target,channel,false,join,sizeof(join),joinBytes);
        error=joinStep("set-ssid",bus.control(26,true,join,joinBytes));
    }else error=joinStep("firmware-join",error);
    if(error){joinDeadline=0;associationResult=2;link(false);}return error;
}
int BrcmSDIOWLAN::request(bool set,Apple80211::Request &r,UInt8 *p) {
    using namespace Apple80211;
    if(stopping)return ENXIO;
    if(r.type==Capabilities && !set) {
        if(r.length<5)return EINVAL;
        bzero(p,r.length);
        // AES-CCM and WPA2. The capability profile
        // is checked with the original ARM Apple80211 client offline.
        const unsigned supported[]={3,14};
        for(unsigned i=0;i<sizeof(supported)/sizeof(supported[0]);++i)p[supported[i]/8]|=1U<<(supported[i]%8);
        r.length=5;return 0;
    }
    if(r.type==RSSIBounds && !set) {
        if(r.length!=16)return EINVAL;
        // BCM4330 scan RSSI is signed dBm. Without these bounds wifid uses
        // its legacy SNR defaults (-19,65,7), filtering every negative RSSI.
        // Keep weak, real BSS records visible down to the reported minimum.
        bzero(p,16);put32(p,1);put32(p+4,(uint32_t)-99);
        put32(p+8,(uint32_t)-1);put32(p+12,(uint32_t)-99);return 0;
    }
    if(r.type==Power) {
        if(r.length!=sizeof(PowerData) || le32(p)!=1)return EINVAL;
        if(set) {
            if(le32(p+4)!=1 || le32(p+8)>1)return EINVAL;
            if(!le32(p+8))powerOff();
            else if(!bus.ready()) {
                bus.stop();if(!bootFirmware())return EIO;
                setProperty("IO80211PowerState",(UInt64)1,32);notify(1);
            }
        }else {bzero(p,r.length);put32(p,1);put32(p+4,1);put32(p+8,bus.ready()?1:0);}
        return 0;
    }
    if(!bus.ready())return ENXIO;
    if(set) {
        if(r.type==Scan)return scan(p,r.length);
        if(r.type==Associate)return associate(p,r.length);
        if(r.type==Disassociate) {
            host->setProperty("WLANHostDisassociateRequests",(UInt64)++disassociateRequests,32);
            joinDeadline=0;associationResult=0;int e=integer(52,0);if(!e){link(false);ssidLength=0;}return e;
        }
        return ENOTSUP;
    }
    switch(r.type) {
    case SSID:
        if(r.length<ssidLength)return EINVAL;if(associated)bcopy(ssid,p,ssidLength);r.length=associated?ssidLength:0;return 0;
    case BSSID:
        if(r.length<6)return EINVAL;bcopy(bssid,p,6);r.length=6;return 0;
    case Auth:
        if(r.length!=12)return EINVAL;bzero(p,12);put32(p,1);put32(p+4,authLower);put32(p+8,authUpper);return 0;
    case State:r.value=associated?4:scanning?1:joinDeadline?3:0;r.length=0;return 0;
    case AssociationResult:r.value=associationResult;r.length=0;return 0;
    case Rate: {
        UInt8 value[4]={0,0,0,0};int e=bus.control(12,false,value,4);if(!e)r.value=le32(value);r.length=0;return e;
    }
    case Channel: {
        if(r.length!=16)return EINVAL;UInt8 value[12];bzero(value,sizeof(value));int e=bus.control(29,false,value,12);
        if(!e){bzero(p,16);put32(p,1);put32(p+4,1);put32(p+8,le32(value+8));put32(p+12,0xa);}return e;
    }
    case RSSI:case Noise: {
        if(r.length!=52)return EINVAL;UInt8 value[12];bzero(value,sizeof(value));
        int e=bus.control(r.type==RSSI?127:135,false,value,r.type==RSSI?12:4);
        // Original 10B329 client reads unit at +8 and the single-radio
        // measurement at +12. The original Broadcom RSSI getter uses unit -1.
        if(!e){bzero(p,52);put32(p,1);put32(p+4,1);put32(p+8,0xffffffff);put32(p+12,le32(value));}return e;
    }
    case ScanResult: {
        if(r.length!=140)return EINVAL;if(scanning || scanReady)return EBUSY;if(scanIndex>=scanCount)return EIO;
        uint32_t address=le32(p+136);unsigned capacity=le16(p+134);
        const BrcmWLAN::ScanRecord &record=scans[scanIndex];
        if(record.ieLength>capacity || (record.ieLength && !address))return EINVAL;
        int e=record.ieLength?copyout(record.ies,(user_addr_t)address,record.ieLength):0;
        if(e)return e;bcopy(record.result,p,136);put32(p+136,address);++scanIndex;return 0;
    }
    case SupportedChannels: {
        if(r.length<8)return EINVAL;UInt8 channels[4+64*4];bzero(channels,sizeof(channels));put32(channels,64);
        int e=bus.control(217,false,channels,sizeof(channels));if(e)return e;
        unsigned count=le32(channels);if(count>64 || count>(r.length-8)/12)return EOVERFLOW;
        bzero(p,r.length);put32(p,1);put32(p+4,count);
        for(unsigned i=0;i<count;++i){unsigned channel=le32(channels+4+i*4);if(!channel || channel>14)return EIO;
            // apple80211_channel carries its own version before channel/flags.
            // The original Settings client uses this table for channel scans.
            put32(p+8+i*12,1);put32(p+12+i*12,channel);put32(p+16+i*12,0xa);}
        r.length=8+count*12;return 0;
    }
    case Country: {
        if(r.length!=8)return EINVAL;UInt8 country[12];bzero(country,sizeof(country));int e=iovar(false,"country",country,sizeof(country));
        if(!e){bzero(p,8);put32(p,1);bcopy(country+8,p+4,3);}return e;
    }
    case 14:if(r.length!=12)return EINVAL;bzero(p,12);put32(p,1);put32(p+4,0x1c);put32(p+8,0x1c);return 0;
    case 15:r.value=1;r.length=0;return 0; // infrastructure station only
    default:return ENOTSUP;
    }
}
