/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef LCD_MOBILE_FRAMEBUFFER_WAIT_CACHE_H
#define LCD_MOBILE_FRAMEBUFFER_WAIT_CACHE_H
#include <stdint.h>
namespace MobileFB {
// Exact release state of completed transactions. The provider's lifecycle/
// mailbox lock serializes this cache independently of its workloop.
// Transaction IDs are never reused; eviction falls back to the gated query.
class ReleasedWaitCache {
    uint32_t transactions[32];bool held[32],online;
public:
    enum State {Unknown,Released,Held};
    ReleasedWaitCache();
    void open();
    void close();
    void remember(uint32_t transaction);
    void rememberHeld(uint32_t transaction);
    void forget(uint32_t transaction);
    bool contains(uint32_t transaction) const;
    State state(uint32_t transaction) const;
};
}
#endif
