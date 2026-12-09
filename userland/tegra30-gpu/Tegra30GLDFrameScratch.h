/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef TEGRA30_GLD_FRAME_SCRATCH_H
#define TEGRA30_GLD_FRAME_SCRATCH_H
#include "Tegra30RenderProgram.h"
#include <stdlib.h>
#include <string.h>
namespace TegraGLD {
// Protected by the GLD registry mutex, including take/put around an unlocked
// admission wait. Checked-out frames are independent; retain at most one
// spare so consecutive draws do not repeatedly map/unmap a 35 KiB allocation.
struct FrameScratch {
    TegraRender::ProgramFrame *spare;
    TegraRender::ProgramFrame *take(bool replacePrograms=false) {
        TegraRender::ProgramFrame *frame=spare;spare=0;
        if(frame && replacePrograms) {
            // These callers replace both stages and uniform counts/active
            // values before submitting. Clear only the mutable draw state;
            // the retained arrays remain initialized.
            const size_t end=__builtin_offsetof(TegraRender::ProgramFrame,attributes);
            memset(frame,0,__builtin_offsetof(TegraRender::ProgramFrame,vertex));
            memset((unsigned char *)frame+end,0,sizeof(*frame)-end);
        }else if(frame)memset(frame,0,sizeof(*frame));
        else frame=(TegraRender::ProgramFrame *)calloc(1,sizeof(*frame));
        return frame;
    }
    void put(TegraRender::ProgramFrame *frame) {
        if(!spare)spare=frame;else free(frame);
    }
    void clear(){free(spare);spare=0;}
};
}
#endif
