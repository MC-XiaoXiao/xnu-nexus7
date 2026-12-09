/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef IO_80211_CONTROLLER_H
#define IO_80211_CONTROLLER_H
#include <IOKit/network/IOEthernetController.h>
#include "Apple80211ABI.h"
class IO80211Controller : public IOEthernetController {
    OSDeclareAbstractStructors(IO80211Controller)
protected:
    virtual IONetworkInterface *createInterface();
public:
    virtual int wirelessRequest(bool,Apple80211::Request &,void *)=0;
};
#endif
