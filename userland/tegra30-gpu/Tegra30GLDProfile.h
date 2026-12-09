/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef TEGRA30_GLD_PROFILE_H
#define TEGRA30_GLD_PROFILE_H
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef __APPLE__
extern "C" uint64_t mach_absolute_time(void);
#endif
namespace TegraGLDProfile {
// Optional native diagnostic. The GLD registry mutex serializes these totals.
// Sample one draw in seventeen, and print only bounded aggregate windows.
// No clock reads or logging occur without NEXUS7_GL_TRACE=profile.
struct Totals {uint64_t ticks[8],first;unsigned draws,samples,reports;};
class Sample {
    Totals &totals;
    const char *name;
    uint64_t first,last,parts[8];
    unsigned phases,at;
    bool active;
    static bool enabled() {
#ifdef __APPLE__
        static int mode=-1;
        if(mode<0){const char *value=getenv("NEXUS7_GL_TRACE");mode=value && !strcmp(value,"profile");}
        return mode==1;
#else
        return false;
#endif
    }
    static uint64_t now() {
#ifdef __APPLE__
        return mach_absolute_time();
#else
        return 0;
#endif
    }
public:
    Sample(Totals &t,const char *n,unsigned count):totals(t),name(n),first(0),last(0),phases(count),at(0),active(false) {
        if(phases<=8 && enabled() && totals.reports<64 && ++totals.draws%17==0) {
            active=true;first=last=now();
        }
    }
    void mark() {if(active && at<phases){uint64_t tick=now();parts[at++]=tick-last;last=tick;}}
    ~Sample() {
        if(!active || at!=phases)return;
        if(!totals.samples)totals.first=first;
        for(unsigned i=0;i<phases;++i)totals.ticks[i]+=parts[i];
        if(++totals.samples!=64)return;
        fprintf(stderr,"[tegra-gld-profile] part=%s samples=%u draws=%u phases=%u first_ticks=%llu end_ticks=%llu ticks=%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu\n",
            name,totals.samples,totals.draws,phases,(unsigned long long)totals.first,(unsigned long long)last,
            (unsigned long long)totals.ticks[0],(unsigned long long)totals.ticks[1],
            (unsigned long long)totals.ticks[2],(unsigned long long)totals.ticks[3],
            (unsigned long long)totals.ticks[4],(unsigned long long)totals.ticks[5],
            (unsigned long long)totals.ticks[6],(unsigned long long)totals.ticks[7]);
        for(unsigned i=0;i<phases;++i)totals.ticks[i]=0;
        totals.samples=0;++totals.reports;
    }
private:
    Sample(const Sample &);Sample &operator=(const Sample &);
};
}
#endif
