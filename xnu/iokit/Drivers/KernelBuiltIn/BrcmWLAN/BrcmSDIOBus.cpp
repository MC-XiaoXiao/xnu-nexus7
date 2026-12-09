/* SPDX-License-Identifier: BSD-2-Clause */
#include "BrcmSDIOBus.h"
#include <sys/errno.h>
using namespace BrcmSDIO;
bool BrcmSDIOBus::setWindow(uint32_t address) {
    unsigned next=address&~0x7fffU;if(next==window)return true;
    unsigned v=next>>8;
    for(unsigned i=0;i<3;++i,v>>=8)if(host->writeByte(1,WindowLow+i,v&255)!=kIOReturnSuccess){window=~0U;faulted=true;return false;}
    window=next;return true;
}
bool BrcmSDIOBus::memory(bool write,uint32_t address,UInt8 *data,unsigned size) {
    if(!host || !data || !size || (address&3) || size>0xffffffffU-address)return false;
    while(size) {
        unsigned offset=address&0x7fff,n=WindowSize-offset;if(n>size)n=size;
        // Function 1's configured block/max byte transfer is 64 bytes.
        // Larger RAM writes need block mode; this transport uses byte mode.
        if(n>64)n=64;
        // The backplane uses 32-bit access for bulk RAM too. Omitting the
        // flag for firmware blocks selects the wrong function-1 aperture.
        // Preserve RAM bytes after a firmware image's partial final word.
        if(n>=4)n&=~3U;
        IOReturn status=kIOReturnIOError;
        if(setWindow(address)) {
            if(n>=4)status=host->transfer(write,1,offset|0x8000,true,data,n);
            else {
                UInt8 word[4];status=host->transfer(false,1,offset|0x8000,true,word,4);
                if(status==kIOReturnSuccess) {
                    if(write){bcopy(data,word,n);status=host->transfer(true,1,offset|0x8000,true,word,4);}
                    else bcopy(word,data,n);
                }
            }
        }
        if(status!=kIOReturnSuccess) {
            host->setProperty("WLANLastMemoryAddress",(UInt64)address,32);
            host->setProperty("WLANLastMemoryBytes",(UInt64)n,32);
            host->setProperty("WLANLastMemoryStatus",(UInt64)(UInt32)status,32);
            faulted=true;return false;
        }
        size-=n;address+=n;data+=n;
    }return true;
}
bool BrcmSDIOBus::read32(uint32_t address,uint32_t &value) {
    UInt8 data[4];if(!memory(false,address,data,4))return false;value=le32(data);return true;
}
bool BrcmSDIOBus::write32(uint32_t address,uint32_t value) {
    UInt8 data[4];put32(data,value);return memory(true,address,data,4);
}
bool BrcmSDIOBus::clock(unsigned request,unsigned available) {
    if(host->writeByte(1,ClockCSR,request)!=kIOReturnSuccess)return false;
    for(unsigned i=0;i<1000;++i) {
        UInt8 value=0;if(host->readByte(1,ClockCSR,value)!=kIOReturnSuccess)return false;
        if(value&available)return true;IOSleep(1);
    }return false;
}
bool BrcmSDIOBus::fifo(bool write,void *data,unsigned size) {
    if(!setWindow(0x18000000) || host->transfer(write,2,0x8000,false,data,size)!=kIOReturnSuccess){faulted=true;return false;}return true;
}
bool BrcmSDIOBus::start(IOSDIOHostController *provider,const UInt8 *firmware,unsigned firmwareSize,const UInt8 *variables,unsigned variablesSize) {
    if(host || !provider || !firmware || !variables)return false;
    host=provider;faulted=false;window=~0U;received=false;haveSequence=false;
    txSequence=rxSequence=flow=0;credit=4;globalFlow=rxPending=false;pendingID=0;
    chip.cpuCore=Core();chip.ram=Core();chip.sdio=Core();chip.radio=Core();chip.ramSize=0;
    rx=(UInt8 *)IOMalloc(MaxFrame);tx=(UInt8 *)IOMalloc(MaxFrame);reply=(UInt8 *)IOMalloc(MaxFrame);
    const char *stage="allocation";
    if(!rx || !tx || !reply)goto failed;
    stage="card-power";
    if(host->power(true)!=kIOReturnSuccess || host->manufacturer()!=0x02d0 || host->product()!=0x4330)goto failed;
    stage="function-1";
    if(host->enableFunction(1,true)!=kIOReturnSuccess || host->setBlockSize(1,64)!=kIOReturnSuccess ||
       host->setBlockSize(2,512)!=kIOReturnSuccess || !clock(ALPRequest,ALPAvailable))goto failed;
    stage="chip-discovery";
    {
        bool discovered=chip.discover();
        host->setProperty("WLANChipID",(UInt64)chip.chipID,32);
        host->setProperty("WLANChipRevision",(UInt64)chip.revision,32);
        host->setProperty("WLANEROMAddress",(UInt64)chip.eromAddress,32);
        host->setProperty("WLANLastDescriptor",(UInt64)chip.lastDescriptor,32);
        host->setProperty("WLANCPUCore",(UInt64)chip.cpuCore.base,32);
        host->setProperty("WLANRAMCore",(UInt64)chip.ram.base,32);
        host->setProperty("WLANSDIOCore",(UInt64)chip.sdio.base,32);
        host->setProperty("WLANRadioCore",(UInt64)chip.radio.base,32);
        char trace[64*9+1];unsigned length=0;
        const char *digits="0123456789abcdef";
        for(unsigned i=0;i<chip.traceCount;++i) {
            for(unsigned j=0;j<8;++j)trace[length++]=digits[(chip.trace[i]>>(28-4*j))&15];
            trace[length++]=' ';
        }
        trace[length]=0;host->setProperty("WLANEROMWords",trace);
        if(!discovered)goto failed;
    }
    // The Grouper BCM4330B2 reports silicon revision 4 (chip ID 0x16044330).
    stage="chip-revision";if(chip.revision!=4)goto failed;
    stage="chip-reset";if(!chip.passive())goto failed;
    host->setProperty("WLANRAMSize",(UInt64)chip.ramSize,32);
    stage="firmware-upload";
    if(!chip.upload(firmware,firmwareSize,variables,variablesSize))goto failed;
    stage="function-2";
    if(!clock(HTRequest,HTAvailable) || !write32(chip.sdio.base+0x48,4U<<16) ||
       host->enableFunction(2,true)!=kIOReturnSuccess || !write32(chip.sdio.base+0x24,0x200000f0) ||
       host->writeByte(1,0x10008,8)!=kIOReturnSuccess)goto failed;
    running=true;
    // Poll the mailbox rather than depending on an unverified board IRQ.
    { uint32_t version=0;
    for(unsigned i=0;i<1000;++i) {
        if(!read32(chip.sdio.base+0x4c,version))break;
        if(version&0xa) {
            if(((version>>16)&255)!=4 || !write32(chip.sdio.base+0x40,2)){stop();return false;}
            host->setProperty("WLANFirmwareStage","ready");return true;
        }IOSleep(1);
    }}stage="firmware-mailbox";
failed:
    host->setProperty("WLANFirmwareStage",stage);stop();return false;
}
void BrcmSDIOBus::stop() {
    running=false;pendingID=0;received=false;
    if(host){host->enableFunction(2,false);host->enableFunction(1,false);host->power(false);host=0;}
    if(rx){bzero(rx,MaxFrame);IOFree(rx,MaxFrame);rx=0;}if(tx){bzero(tx,MaxFrame);IOFree(tx,MaxFrame);tx=0;}
    if(reply){bzero(reply,MaxFrame);IOFree(reply,MaxFrame);reply=0;}window=~0U;
}
bool BrcmSDIOBus::send(unsigned channel,const void *payload,unsigned bytes,bool bdc) {
    if(!ready() || !payload || bytes>MaxFrame-HeaderSize-(bdc?BDCSize:0))return false;
    unsigned size=bytes+(bdc?BDCSize:0);
    if(!encodeHeader(tx,MaxFrame,size,channel,txSequence))return false;
    unsigned offset=HeaderSize;
    if(bdc){tx[offset]=0x20;tx[offset+1]=tx[offset+2]=tx[offset+3]=0;offset+=BDCSize;}
    // control() constructs its header in tx+HeaderSize; bcopy permits overlap.
    bcopy(payload,tx+offset,bytes);unsigned wire=round4(offset+bytes);
    bzero(tx+offset+bytes,wire-offset-bytes);
    bool ok=fifo(true,tx,wire);bzero(tx,wire);
    if(!ok)return false;++txSequence;return true;
}
bool BrcmSDIOBus::receive() {
    if(!fifo(false,rx,64))return false;
    if(!le16(rx) && !le16(rx+2)){rxPending=false;return false;}
    Header h;if(!header(rx,64,h)){
        host->setProperty("WLANBadRXLength",(UInt64)le32(rx),32);
        host->setProperty("WLANBadRXHeader",(UInt64)le32(rx+4),32);
        faulted=true;return false;
    }
    if(h.length>64 && !fifo(false,rx+64,round4(h.length-64)))return false;
    // Duplicate or skipped frames cannot be safely replayed as network input.
    if(haveSequence && h.sequence!=rxSequence){faulted=true;return false;}
    haveSequence=true;rxSequence=h.sequence+1;credit=h.credit;flow=h.flow;rxPending=h.nextLength!=0;
    UInt8 *p=rx+h.offset;unsigned size=h.length-h.offset;
    if(!size)return true; // A credit update can carry no protocol payload.
    if(h.channel==Control) {
        ControlReply r;if(!controlReply(p,size,r)){faulted=true;return false;}
        if(pendingID && r.id==pendingID && r.command==pendingCommand) {
            if(r.error) {
                host->setProperty("WLANControlErrorCommand",(UInt64)r.command,32);
                host->setProperty("WLANControlFirmwareStatus",(UInt64)(UInt32)r.status,32);
            }
            replyLength=r.length;replyNeeded=r.needed;bcopy(p+CDCSize,reply,replyLength);replyStatus=r.error?EIO:0;firmwareStatus=r.error?r.status:0;received=true;
        }
    }else if(h.channel==Data || h.channel==Event) {
        unsigned offset,bytes;
        if(!dataPayload(p,size,offset,bytes,h.channel==Event?MaxFrame:1514)){faulted=true;return false;}
        if(input)input(context,p+offset,bytes,h.channel==Event);
    }else {faulted=true;return false;}
    return true;
}
bool BrcmSDIOBus::poll(unsigned budget) {
    if(!ready())return false;uint32_t status;
    if(!read32(chip.sdio.base+0x20,status))return false;
    if(status&0x00007f00U){host->setProperty("WLANBusInterruptError",(UInt64)status,32);faulted=true;return false;}
    if(status&0x20)globalFlow=(status&0x10)!=0;
    if(status&0x80) {
        uint32_t mail;if(!read32(chip.sdio.base+0x4c,mail))return false;
        if(mail&0x10){host->setProperty("WLANBusMailboxError",(UInt64)mail,32);faulted=true;return false;}
        if(mail&4)flow=mail>>24;
        if(!write32(chip.sdio.base+0x40,2))return false;
    }
    if(status&0xf0)if(!write32(chip.sdio.base+0x20,status&0xf0))return false;
    // SDIO core rev 7 uses the level-sensitive FIFO-data bit on Grouper.
    // Older firmware can instead signal through the software mailbox bit.
    if(status&(0x40U|0x00800000U))rxPending=true;
    if(rxPending) {
        for(unsigned i=0;i<budget && ready() && rxPending;++i)if(!receive())break;
    }return ready();
}
int BrcmSDIOBus::control(unsigned command,bool set,void *data,unsigned bytes,unsigned *actual) {
    firmwareStatus=0; // Never reuse an earlier request's error for fallback.
    if(!ready())return ENXIO;
    if(pendingID || bytes>MaxControl || (bytes && !data))return EINVAL;
    for(unsigned i=0;i<1000 && !hasCredit(txSequence,credit);++i){if(!poll())return EIO;IOSleep(1);}
    if(!hasCredit(txSequence,credit))return ETIMEDOUT;
    ++requestID;if(!requestID)++requestID;pendingID=requestID;pendingCommand=command;received=false;replyLength=0;bzero(reply,MaxFrame);
    UInt8 *p=tx+HeaderSize;put32(p,command);put32(p+4,bytes);put32(p+8,(uint32_t(requestID)<<16)|(set?2:0));put32(p+12,0);
    if(bytes)bcopy(data,p+CDCSize,bytes);
    if(!send(Control,p,CDCSize+bytes,false)){pendingID=0;return EIO;}
    for(unsigned i=0;i<1000 && !received && ready();++i){poll(1);if(!received)IOSleep(1);}
    pendingID=0;
    if(!received){
        host->setProperty("WLANControlTimeoutCommand",(UInt64)command,32);
        uint32_t status;if(read32(chip.sdio.base+0x20,status))host->setProperty("WLANControlInterrupt",(UInt64)status,32);
        faulted=true;return ETIMEDOUT;
    }
    if(replyStatus)return replyStatus;
    // The dongle can pad its control body beyond the requested buffer.
    // CDC's needed length determines overflow; never copy wire padding.
    if(!set && replyNeeded>bytes) {
        host->setProperty("WLANControlReplyNeeded",(UInt64)replyNeeded,32);
        host->setProperty("WLANControlReplyBytes",(UInt64)replyLength,32);
        return EOVERFLOW;
    }
    if(!set && replyLength>bytes)replyLength=bytes;
    if(!set && replyLength)bcopy(reply,data,replyLength);if(actual)*actual=replyLength;return 0;
}
