/* SPDX-License-Identifier: BSD-2-Clause
 * Minimal platform support for original iOS6 firmware clients: power profile
 * defaults, unprotected-volume keybag state, and executable entitlements.
 * Selected through iokit/conf/files.arm and TEGRA30_USERLAND in the setup build.
 */
#if defined(BOARD_CONFIG_TEGRA30_NEXUS7)
#include <IOKit/IOService.h>
#include <IOKit/IOUserClient.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IOLib.h>
#include <libkern/OSByteOrder.h>
#include "Nexus7KeyStore.h"
extern "C" {
#include <sys/proc.h>
#include <sys/ubc.h>
}

/* IOKit's iOS6 energy preferences need the platform override path to make
 * mutable copies of all three nested power-source dictionaries. An empty
 * override preserves every firmware default; it claims no hardware features.
 */
class Nexus7PowerProfile : public IOService {
    OSDeclareDefaultStructors(Nexus7PowerProfile)
public:
    virtual bool start(IOService *provider) {
        if(!IOService::start(provider))return false;
        if(provider->getProperty("SystemPowerProfileOverrideDict"))return true;
        OSDictionary *defaults=OSDictionary::withCapacity(1);
        if(!defaults)return false;
        bool installed=provider->setProperty("SystemPowerProfileOverrideDict",defaults);
        defaults->release();
        if(installed)IOLog("[nexus7-power] firmware default profile override published\n");
        return installed;
    }
};
OSDefineMetaClassAndStructors(Nexus7PowerProfile,IOService)

/* The development volume has no content protection or stored passcode. Expose
 * that state and software-wrap keychain data keys using separately provisioned
 * random class keys. Passcode mutation and protected-volume bags are unsupported. */
class Nexus7KeyStoreClient : public IOUserClient {
    OSDeclareDefaultStructors(Nexus7KeyStoreClient)
    bool closed,keyAccess;
public:
    virtual bool initWithTask(task_t t,void *s,UInt32 type,OSDictionary *p) {
        closed=false;keyAccess=NexusSoftwareKeyStore::taskAuthorized(t);
        return t && IOUserClient::initWithTask(t,s,type,p);
    }
    virtual IOReturn clientClose() {closed=true;terminate();return kIOReturnSuccess;}
    virtual IOReturn externalMethod(uint32_t,IOExternalMethodArguments *,
                                    IOExternalMethodDispatch * =0,OSObject * =0,void * =0);
};
class AppleKeyStore : public IOService {
    OSDeclareDefaultStructors(AppleKeyStore)
public:
    virtual bool start(IOService *provider) {
#if CONFIG_PROTECT
        /* A protected volume needs its real key-store implementation. */
        return false;
#else
        if(!IOService::start(provider) || !NexusSoftwareKeyStore::initialize())return false;
        IORegistryEntry *defaults=IORegistryEntry::fromPath("/defaults",gIODTPlane);
        if(defaults){defaults->setProperty("no-effaceable-storage",kOSBooleanTrue);defaults->release();}
        setName("AppleKeyStore");registerService();
        IOLog("[nexus7-keybag] unprotected data volume, no passcode\n");return true;
#endif
    }
    virtual IOReturn newUserClient(task_t,void *,UInt32,OSDictionary *,IOUserClient **);
};
OSDefineMetaClassAndStructors(Nexus7KeyStoreClient,IOUserClient)
OSDefineMetaClassAndStructors(AppleKeyStore,IOService)

IOReturn AppleKeyStore::newUserClient(task_t task,void *security,UInt32 type,
                                    OSDictionary *properties,IOUserClient **out) {
    if(!out || type!=0)return kIOReturnBadArgument;
    *out=0;
    if(NexusSoftwareKeyStore::taskAuthorized(task)) {
        IOReturn result=NexusSoftwareKeyStore::prepare();
        if(result!=kIOReturnSuccess)return result;
        setProperty("SoftwareKeyStoreReady",kOSBooleanTrue);
    }
    Nexus7KeyStoreClient *client=new Nexus7KeyStoreClient;
    if(!client)return kIOReturnNoMemory;
    if(!client->initWithTask(task,security,type,properties) || !client->attach(this)) {
        client->release();return kIOReturnError;
    }
    if(!client->start(this)){client->detach(this);client->release();return kIOReturnError;}
    *out=client;return kIOReturnSuccess;
}

IOReturn Nexus7KeyStoreClient::externalMethod(uint32_t selector,IOExternalMethodArguments *a,
                          IOExternalMethodDispatch *,OSObject *,void *) {
    if(closed)return kIOReturnNotOpen;
    if(selector==10 || selector==11)return NexusSoftwareKeyStore::crypt(keyAccess,selector==10,a);
    if(selector==23)return NexusSoftwareKeyStore::uuid(a);
    if(!a || a->structureInputSize || a->structureInputDescriptor)
        return kIOReturnBadArgument;
    if(selector==0 && !a->scalarInputCount && !a->scalarOutputCount &&
       !a->structureOutputSize && !a->structureOutputDescriptor)return kIOReturnSuccess;
    if(a->scalarOutput && a->scalarOutputCount>=1 && !a->structureOutputSize &&
       !a->structureOutputDescriptor) {
        uint64_t value;
        if(selector==14 && !a->scalarInputCount)value=1; // live system-bag handle
        else if(selector==17 && !a->scalarInputCount)value=3; // no passcode
        else if(selector==7 && a->scalarInputCount==1 && a->scalarInput &&
                a->scalarInput[0]<=1)value=4; // unlocked since boot
        else goto unsupported;
        a->scalarOutput[0]=value;a->scalarOutputCount=1;return kIOReturnSuccess;
    }
    if((selector==17 || selector==35) && !a->scalarInputCount && !a->scalarOutputCount &&
       a->structureOutput && a->structureOutputSize>=42 && !a->structureOutputDescriptor) {
        unsigned char *out=(unsigned char *)a->structureOutput;
        bzero(out,42);OSWriteLittleInt32(out,0,2);OSWriteLittleInt32(out,4,3);
        OSWriteLittleInt32(out,20,4);a->structureOutputSize=42;return kIOReturnSuccess;
    }
unsupported:
    static unsigned unsupportedCount;
    if(unsupportedCount++<16)
        IOLog("[nexus7-keybag] unsupported selector=%u in=%u/%lu out=%u/%lu\n",selector,
              a->scalarInputCount,(unsigned long)a->structureInputSize,
              a->scalarOutputCount,(unsigned long)a->structureOutputSize);
    return kIOReturnUnsupported;
}

class Nexus7EntitlementClient : public IOUserClient {
    OSDeclareDefaultStructors(Nexus7EntitlementClient)
    bool closed;
public:
    virtual bool initWithTask(task_t t,void *s,UInt32 type,OSDictionary *p) {
        closed=false;return t && IOUserClient::initWithTask(t,s,type,p);
    }
    virtual IOReturn clientClose() { closed=true;terminate();return kIOReturnSuccess; }
    virtual IOReturn externalMethod(uint32_t,IOExternalMethodArguments *,
                                    IOExternalMethodDispatch * =0,OSObject * =0,void * =0);
};
class AppleMobileFileIntegrity : public IOService {
    OSDeclareDefaultStructors(AppleMobileFileIntegrity)
public:
    virtual bool start(IOService *provider) {
        if(!IOService::start(provider))return false;
        setName("AppleMobileFileIntegrity");registerService();
        IOLog("[nexus7-amfi] original executable entitlement query online\n");return true;
    }
    virtual IOReturn newUserClient(task_t,void *,UInt32,OSDictionary *,IOUserClient **);
};
OSDefineMetaClassAndStructors(Nexus7EntitlementClient,IOUserClient)
OSDefineMetaClassAndStructors(AppleMobileFileIntegrity,IOService)

IOReturn AppleMobileFileIntegrity::newUserClient(task_t task,void *security,UInt32 type,
                                                OSDictionary *properties,IOUserClient **out) {
    if(!out || type!=0)return kIOReturnBadArgument;
    *out=0;Nexus7EntitlementClient *client=new Nexus7EntitlementClient;
    if(!client)return kIOReturnNoMemory;
    if(!client->initWithTask(task,security,type,properties) || !client->attach(this)) {
        client->release();return kIOReturnError;
    }
    if(!client->start(this)){client->detach(this);client->release();return kIOReturnError;}
    *out=client;return kIOReturnSuccess;
}

IOReturn Nexus7EntitlementClient::externalMethod(uint32_t selector,IOExternalMethodArguments *a,
                                                IOExternalMethodDispatch *,OSObject *,void *) {
    if(closed)return kIOReturnNotReady;
    if(selector!=1)return kIOReturnUnsupported;
    if(!a || a->scalarInputCount || a->scalarOutputCount ||
       a->structureInputDescriptor || a->structureOutputDescriptor ||
       a->structureInputSize!=32 || !a->structureInput || !a->structureOutput)
        return kIOReturnBadArgument;
    uint32_t token[8];memcpy(token,a->structureInput,sizeof(token));
    proc_t target=proc_find(token[5]);
    if(!target)return kIOReturnNotFound;
    IOReturn result=kIOReturnNotFound;
    if((uint32_t)proc_pidversion(target)==token[7]) {
        void *blob=0;size_t length=0;
        int error=cs_entitlements_blob_get(target,&blob,&length);
        if(!error && blob && length>=8 && length<=65536) {
            uint32_t header[2];memcpy(header,blob,sizeof(header));
            if(OSSwapBigToHostInt32(header[0])==0xfade7171 &&
               OSSwapBigToHostInt32(header[1])==length) {
                size_t xml=length-8;
                if(xml+1<=a->structureOutputSize) {
                    memcpy(a->structureOutput,(char *)blob+8,xml);
                    ((char *)a->structureOutput)[xml]=0;
                    a->structureOutputSize=xml+1;result=kIOReturnSuccess;
                } else result=kIOReturnNoSpace;
            } else result=kIOReturnBadMedia;
        }
        static unsigned logs;
        if(logs++<16)IOLog("[nexus7-amfi] pid=%u entitlement-bytes=%u error=%d result=%x\n",
                           token[5],(unsigned)length,error,result);
    }
    proc_rele(target);return result;
}
#endif
