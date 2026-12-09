/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef BRCM_SDIO_BUS_H
#define BRCM_SDIO_BUS_H
#include "../SDIO/IOSDIOHostController.h"
#include "BrcmSDIOChip.h"
#include <IOKit/IOLib.h>

class BrcmSDIOBus {
    IOSDIOHostController *host;
    UInt8 *rx,*tx,*reply;unsigned window,replyLength,replyNeeded;
    uint16_t requestID,pendingID;unsigned pendingCommand;
    uint8_t txSequence,rxSequence,credit,flow;bool running,faulted,received,globalFlow,haveSequence,rxPending;
    int replyStatus;int32_t firmwareStatus;
    BrcmSDIO::Chip<BrcmSDIOBus> chip;
    bool setWindow(uint32_t);
    bool clock(unsigned,unsigned);
    bool fifo(bool,void *,unsigned);
    bool receive();
    bool send(unsigned,const void *,unsigned,bool);
public:
    typedef void (*Input)(void *,const UInt8 *,unsigned,bool);
    Input input;void *context;
    BrcmSDIOBus():host(0),rx(0),tx(0),reply(0),window(~0U),replyLength(0),replyNeeded(0),requestID(0),pendingID(0),
        pendingCommand(0),txSequence(0),rxSequence(0),credit(4),flow(0),running(false),faulted(false),
        received(false),globalFlow(false),haveSequence(false),rxPending(false),replyStatus(0),firmwareStatus(0),chip(*this),input(0),context(0){}
    bool start(IOSDIOHostController *,const UInt8 *,unsigned,const UInt8 *,unsigned);
    void stop();
    bool poll(unsigned budget=16);
    bool ready() const{return running && !faulted;}
    bool canTransmit() const{return ready() && !globalFlow && !(flow&1) && BrcmSDIO::hasCredit(txSequence,credit) && uint8_t(credit-txSequence)>1;}
    int control(unsigned,bool,void *,unsigned,unsigned *actual=0);
    int32_t lastFirmwareStatus() const{return firmwareStatus;}
    bool transmit(const void *data,unsigned size){return size>=14 && size<=1514 && canTransmit() && send(BrcmSDIO::Data,data,size,true);}
    bool memory(bool,uint32_t,UInt8 *,unsigned);
    bool read32(uint32_t,uint32_t &);
    bool write32(uint32_t,uint32_t);
    void delayUS(unsigned us){IODelay(us);}
};
#endif
