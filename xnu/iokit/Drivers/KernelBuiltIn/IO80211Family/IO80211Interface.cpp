/* SPDX-License-Identifier: BSD-2-Clause */
#include "IO80211Controller.h"
#include <IOKit/network/IOEthernetInterface.h>
#include <IOKit/IOLib.h>
extern "C" {
#include <sys/errno.h>
#include <sys/systm.h>
#include <sys/proc.h>
#include <sys/kauth.h>
}
class IO80211Interface : public IOEthernetInterface {
    OSDeclareDefaultStructors(IO80211Interface)
protected:
    virtual SInt32 performCommand(IONetworkController *,unsigned long,void *,void *);
};
OSDefineMetaClassAndStructors(IO80211Interface,IOEthernetInterface)
OSDefineMetaClassAndAbstractStructors(IO80211Controller,IOEthernetController)

IONetworkInterface *IO80211Controller::createInterface() {
    IO80211Interface *interface=new IO80211Interface;
    if(interface && !interface->init(this)){interface->release();interface=0;}
    if(interface){interface->setProperty("IOInterfaceRole",(UInt64)0,32);interface->setProperty("IO80211InterfaceRole",(UInt64)0,32);}
    if(interface)interface->setProperty("IOInterfaceSubFamily",(UInt64)IFNET_SUBFAMILY_WIFI,32);
    return interface;
}
SInt32 IO80211Interface::performCommand(IONetworkController *c,unsigned long cmd,void *a0,void *a1) {
    if(cmd!=Apple80211::Get && cmd!=Apple80211::Set)return IOEthernetInterface::performCommand(c,cmd,a0,a1);
    IO80211Controller *controller=OSDynamicCast(IO80211Controller,c);
    if(!controller || !a1)return EINVAL;
    proc_t process=proc_self();
    if(!process)return EINVAL;
    bool is64=proc_is64bit(process);proc_rele(process);
    if(is64)return ENOTSUP;
    Apple80211::Request &request=*(Apple80211::Request *)a1;
    if(!Apple80211::validRequest(request))return EINVAL;
    bool set=cmd==Apple80211::Set;
    if(set && suser(kauth_cred_get(),0))return EPERM;
    void *payload=0;int error=0;unsigned capacity=request.length;
    if(capacity) {
        payload=IOMalloc(capacity);if(!payload)return ENOMEM;
        bzero(payload,capacity);
        // GET requests contain version and query inputs as well as output.
        error=copyin((user_addr_t)request.data,payload,capacity);
    }
    if(!error)error=controller->wirelessRequest(set,request,payload);
    if(!error && request.length>capacity)error=EOVERFLOW;
    if(!error && !set && request.length)error=copyout(payload,(user_addr_t)request.data,request.length);
    if(payload){bzero(payload,capacity);IOFree(payload,capacity);}return error;
}
