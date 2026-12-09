/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef TEGRA30_GRAPHICS_REQUEST_H
#define TEGRA30_GRAPHICS_REQUEST_H
#include <stdint.h>
#include "Tegra30GraphicsABI.h"
namespace TegraGraphicsRequest {
struct Validated { uint32_t bufferClass,bytes,mappedBytes; };
// Validate a complete task-visible reply before exposing it to GLD. The
// records contain user mappings, never GPU addresses; high halves must be
// zero on the ARM32 contract and every range must stay below taskLimit.
bool validateReply(const void *,uint32_t count,uint32_t privateBytes,
                   uint32_t taskLimit);
// Converts Apple's task-visible request into a bounded kernel allocation geometry.
// It never accepts a task address and does not allocate or map memory.
bool validate(const TegraGraphics::RequestDataBuffer &,Validated &);
// Checks only the Apple wire request and this backend's bounded per-class
// allocation budget. It does not accept or interpret task pointers.
bool validateSubmit(const TegraGraphics::SubmitRequest &,uint32_t maxBytes);
bool replySize(uint32_t count,uint32_t privateBytes,uint32_t &bytes);
}
#endif
