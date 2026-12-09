/*
 * Copyright 2013, winocm. <winocm@icloud.com>
 * All rights reserved.
 * 
 * Redistribution and use in source and binary forms, with or without modification,
 * are permitted provided that the following conditions are met:
 * 
 *   Redistributions of source code must retain the above copyright notice, this
 *   list of conditions and the following disclaimer.
 * 
 *   Redistributions in binary form must reproduce the above copyright notice, this
 *   list of conditions and the following disclaimer in the documentation and/or
 *   other materials provided with the distribution.
 * 
 *   If you are going to use this software in any form that does not involve
 *   releasing the source to this project or improving it, let me know beforehand.
 *
 * THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS" AND
 * ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED
 * WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE
 * DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDER OR CONTRIBUTORS BE LIABLE FOR
 * ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES
 * (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES;
 * LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON
 * ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
 * (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS
 * SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
 */

/*
 * ARM event timer.
 */

#include <arm/arch.h>
#include <mach/mach_types.h>

#include <kern/clock.h>
#include <kern/thread.h>
#include <kern/sched.h>
#include <kern/timer.h>
#include <kern/timer_queue.h>
#include <kern/processor.h>
#include <kern/macro_help.h>
#include <kern/spl.h>
#include <kern/etimer.h>
#include <kern/pms.h>
#include <kern/queue.h>

#include <machine/commpage.h>
#include <machine/machine_routines.h>

#ifndef __LP64__

static inline void timer_memory_barrier(void)
{
#if defined(_ARM_ARCH_7)
    __asm__ __volatile__("dmb ish" ::: "memory");
#else
    __asm__ __volatile__("mcr p15, 0, %0, c7, c10, 5"
                         :: "r" (0) : "memory");
#endif
}

/**
 * timer_grab
 *
 * Return the raw timer value from the timer.
 */
uint64_t timer_grab(timer_t timer)
{
    /* The shared accumulator follows tstamp. A stable high/check pair
     * protects a carry publication; low-only updates are atomic32 stores. */
    volatile struct timer *value = timer;
    uint32_t high, low, check;
    do {
        high = value->high_bits;
        timer_memory_barrier();
        low = value->low_bits;
        timer_memory_barrier();
        check = value->high_bits_check;
    } while (high != check);
    return ((uint64_t)high << 32) | low;
}

/**
 * timer_update
 *
 * Update the raw timer value.
 */
void timer_update(timer_t timer, uint32_t new_high, uint32_t new_low)
{
    /* Shared callers serialize writes with scheduler IRQ exclusion; private
     * idle snapshots need no new lock. Publish check, low, then high, matching
     * kern/timer.h and its original 32-bit hardware-interface protocol. */
    volatile struct timer *value = timer;
    value->high_bits_check = new_high;
    timer_memory_barrier();
    value->low_bits = new_low;
    timer_memory_barrier();
    value->high_bits = new_high;
}
#endif /* !__LP64__ */

/**
 * etimer_set_deadline
 *
 * Set the clock deadline.
 */
void etimer_set_deadline(uint64_t deadline)
{
    rtclock_timer_t *mytimer;
    spl_t s;
    cpu_data_t *pp;

    s = splclock();             /* no interruptions */
    pp = current_cpu_datap();

    mytimer = &pp->rt_timer;    /* Point to the timer itself */
    mytimer->deadline = deadline;   /* Set the new expiration time */

    etimer_resync_deadlines();

    splx(s);
}

/**
 * etimer_resync_deadlines
 *
 * Resynchronize the timer deadlines, called from the interrupt routine.
 */

void etimer_resync_deadlines(void)
{
    uint64_t deadline;
    rtclock_timer_t *mytimer;
    spl_t s = splclock();
    cpu_data_t *pp;

    pp = current_cpu_datap();
    deadline = EndOfAllTime;

    /*
     * If we have a clock timer set, pick that.
     */
    mytimer = &pp->rt_timer;
    if (!mytimer->has_expired && 0 < mytimer->deadline
        && mytimer->deadline < EndOfAllTime)
        deadline = mytimer->deadline;

    /*
     * Go and set the "pop" event.
     */

    if (deadline > 0 && deadline <= pp->rtcPop) {
        /* setPop records the actual deadline after decrementer clamping. */
        (void)setPop(deadline);
    }

    splx(s);
}

/**
 * etimer_intr
 *
 * Timer interrupt routine, called from the realtime clock interrupt
 * routine.
 */
void etimer_intr(int inuser, uint64_t iaddr)
{
    uint64_t abstime;
    rtclock_timer_t *mytimer;
    cpu_data_t *pp;
    int32_t latency;

    pp = current_cpu_datap();

    pp->timer_cnt++;
    SCHED_STATS_TIMER_POP(current_processor());

    abstime = mach_absolute_time(); /* Get the time now */

    /*
     * has a pending clock timer expired? 
     */
    mytimer = &pp->rt_timer;    /* Point to the event timer */
    if (mytimer->deadline <= abstime) {
        mytimer->has_expired = TRUE;    /* Remember that we popped */
        /* Callouts may requeue themselves; the consumed deadline must no
         * longer suppress their new deadline in timer_queue_assign(). */
        mytimer->deadline = EndOfAllTime;
        mytimer->deadline = timer_queue_expire(&mytimer->queue, abstime);
        mytimer->has_expired = FALSE;
    }

    pp->rtcPop = EndOfAllTime;  /* any real deadline will be earlier */
    /*
     * schedule our next deadline 
     */

    etimer_resync_deadlines();
}

/**
 * timer_queue_assign
 *
 * Assign a deadline and return the current processor's timer queue.
 */
mpqueue_head_t *timer_queue_assign(uint64_t deadline)
{
    cpu_data_t *cdp = current_cpu_datap();
    mpqueue_head_t *queue;

    if (cdp->cpu_running) {
        queue = &cdp->rt_timer.queue;
        if (deadline < cdp->rt_timer.deadline) {
            etimer_set_deadline(deadline);
        }
    } else {
        queue = &cpu_datap(master_cpu)->rt_timer.queue;
    }

    return (queue);
}

/**
 * timer_call_slop
 *
 * Used for coalescing timer deadlines.
 */
uint64_t timer_call_slop(uint64_t deadline)
{
    uint64_t now = mach_absolute_time();
    thread_t thread = current_thread();

    if (thread != THREAD_NULL && thread->sched_pri >= BASEPRI_RTQUEUES)
        return 0;

    if (deadline > now) {
        return MIN((deadline - now) >> 3, NSEC_PER_MSEC);   /* Min of 12.5% and 1ms */
    }

    return 0;
}

/**
 * timer_queue_cancel
 *
 * Remove a timer from the queue.
 */
void timer_queue_cancel(mpqueue_head_t * queue, uint64_t deadline,
                        uint64_t new_deadline)
{
    if (queue == &current_cpu_datap()->rt_timer.queue) {
        if (deadline < new_deadline) {
            etimer_set_deadline(new_deadline);
        }
    }
}
