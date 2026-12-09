/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef IO_SDIO_HOST_CONTROLLER_H
#define IO_SDIO_HOST_CONTROLLER_H
#include <IOKit/IOService.h>

// Host providers serialize each operation. A client owns the host while open;
// functions 1 and 2 can therefore share a backplane window without interleaving.
class IOSDIOHostController : public IOService {
    OSDeclareAbstractStructors(IOSDIOHostController)
public:
    virtual IOReturn power(bool)=0;
    virtual IOReturn readByte(unsigned,unsigned,UInt8 &)=0;
    virtual IOReturn writeByte(unsigned,unsigned,UInt8)=0;
    virtual IOReturn transfer(bool,unsigned,unsigned,bool,void *,unsigned)=0;
    virtual IOReturn setBlockSize(unsigned,unsigned)=0;
    virtual IOReturn enableFunction(unsigned,bool)=0;
    virtual UInt16 manufacturer() const=0;
    virtual UInt16 product() const=0;
};
#endif
