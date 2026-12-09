/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef NEXUS7_KEY_STORE_H
#define NEXUS7_KEY_STORE_H
#include <IOKit/IOUserClient.h>
namespace NexusSoftwareKeyStore {
bool initialize();
bool taskAuthorized(task_t);
IOReturn prepare();
IOReturn crypt(bool permitted,bool wrapping,IOExternalMethodArguments *);
IOReturn uuid(IOExternalMethodArguments *);
}
#endif
