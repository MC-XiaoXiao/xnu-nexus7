/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef NEXUS_AUDIO_DIAGNOSTICS_H
#define NEXUS_AUDIO_DIAGNOSTICS_H
#include <stdint.h>
namespace NexusAudio {
struct PCMObservation {unsigned nonzero,peak;};
inline PCMObservation inspectPCM(const volatile int16_t *pcm,unsigned samples) {
    PCMObservation result={0,0};
    for (unsigned i=0;i<samples;++i) {
        int value=pcm[i];unsigned magnitude=unsigned(value<0?-value:value);
        if (value) ++result.nonzero;
        if (magnitude>result.peak) result.peak=magnitude;
    }
    return result;
}
}
#endif
