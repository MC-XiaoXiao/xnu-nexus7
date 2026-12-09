/*
 * Copyright (c) 2012-2013 Apple Inc. All rights reserved.
 *
 * @APPLE_OSREFERENCE_LICENSE_HEADER_START@
 *
 * This file contains Original Code and/or Modifications of Original Code
 * as defined in and that are subject to the Apple Public Source License
 * Version 2.0 (the 'License'). You may not use this file except in
 * compliance with the License. The rights granted to you under the License
 * may not be used to create, or enable the creation or redistribution of,
 * unlawful or unlicensed copies of an Apple operating system, or to
 * circumvent, violate, or enable the circumvention or violation of, any
 * terms of an Apple operating system software license agreement.
 *
 * Please obtain a copy of the License at
 * http://www.opensource.apple.com/apsl/ and read it before using this file.
 *
 * The Original Code and all software distributed under the License are
 * distributed on an 'AS IS' basis, WITHOUT WARRANTY OF ANY KIND, EITHER
 * EXPRESS OR IMPLIED, AND APPLE HEREBY DISCLAIMS ALL SUCH WARRANTIES,
 * INCLUDING WITHOUT LIMITATION, ANY WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE, QUIET ENJOYMENT OR NON-INFRINGEMENT.
 * Please see the License for the specific language governing rights and
 * limitations under the License.
 *
 * @APPLE_OSREFERENCE_LICENSE_HEADER_END@
 */

#include <sys/param.h>
#include <sys/systm.h>
#include <sys/kernel.h>
#include <sys/mcache.h>
#include <sys/socket.h>
#include <sys/socketvar.h>
#include <sys/syslog.h>
#include <sys/protosw.h>
#include <sys/sysctl.h>

#include <mach/sdt.h>

#include <netinet/mp_pcb.h>
#include <netinet/mptcp_var.h>
#include <netinet/mptcp_timer.h>
#include <netinet/mptcp_seq.h>

#include <kern/locks.h>

/*
 * MPTCP Retransmission Timer comes into play only when subflow level
 * data is acked, but Data ACK is not received. Time is in seconds.
 */
static u_int32_t mptcp_rto = 3;
SYSCTL_INT(_net_inet_mptcp, OID_AUTO, rto, CTLFLAG_RW | CTLFLAG_LOCKED,
	&mptcp_rto, 0, "MPTCP Retransmission Timeout");

static int mptcp_nrtos = 3;
SYSCTL_INT(_net_inet_mptcp, OID_AUTO, nrto, CTLFLAG_RW | CTLFLAG_LOCKED,
	&mptcp_nrtos, 0, "MPTCP Retransmissions");

/*
 * MPTCP connections timewait interval in seconds.
 */
static u_int32_t mptcp_tw = 60;
SYSCTL_INT(_net_inet_mptcp, OID_AUTO, tw, CTLFLAG_RW | CTLFLAG_LOCKED,
	&mptcp_tw, 0, "MPTCP Timewait Period");

static uint32_t
mptcp_timer_now(void)
{
	struct timeval now;

	microuptime(&now);
	return ((uint32_t)((uint64_t)now.tv_sec * hz +
	    (uint64_t)now.tv_usec * hz / 1000000));
}

static uint32_t
mptcp_timer_interval(uint32_t seconds)
{
	uint64_t ticks = (uint64_t)seconds * hz;

	/* Keep elapsed-time comparisons within the wrapping clock's half range. */
	return ((ticks > INT32_MAX) ? INT32_MAX : ((ticks == 0) ? 1 : ticks));
}

static int
mptcp_timer_demux(struct mptses *mpte, uint32_t now_ticks)
{
	struct mptcb *mp_tp = mpte->mpte_mptcb;
	int resched_timer;

	DTRACE_MPTCP2(timer, struct mptses *, mpte, struct mptcb *, mp_tp);
	MPTE_LOCK_ASSERT_HELD(mpte);
	MPT_LOCK(mp_tp);
	if (mp_tp->mpt_timer_vals & MPTT_REXMT) {
		if (MPTCP_SEQ_GEQ(mp_tp->mpt_snduna, mp_tp->mpt_sndmax)) {
			mptcp_cancel_timer(mp_tp, MPTT_REXMT);
		} else if ((uint32_t)(now_ticks - mp_tp->mpt_rxtstart) >=
		    mptcp_timer_interval(mptcp_rto)) {
			struct mptsub *mpts;

			if (mp_tp->mpt_rxtshift >= mptcp_nrtos) {
				mp_tp->mpt_softerror = ETIMEDOUT;
				DTRACE_MPTCP1(error, struct mptcb *, mp_tp);
				mptcp_cancel_all_timers(mp_tp);
				(void) mptcp_drop(mpte, mp_tp, ETIMEDOUT);
			} else {
				mp_tp->mpt_rxtshift++;
				mp_tp->mpt_rxtstart = now_ticks;
				mp_tp->mpt_rtseq = mp_tp->mpt_snduna;
				MPT_UNLOCK(mp_tp);
				mpts = mptcp_get_subflow(mpte, NULL);
				if (mpts != NULL) {
					MPTS_LOCK(mpts);
					MPT_LOCK(mp_tp);
					mpts->mpts_sndnxt = mp_tp->mpt_snduna;
					mp_tp->mpt_sndnxt = mp_tp->mpt_snduna;
					MPT_UNLOCK(mp_tp);
					MPTS_UNLOCK(mpts);
					(void) mptcp_output(mpte);
				}
				MPT_LOCK(mp_tp);
			}
		}
	}
	if (mp_tp->mpt_timer_vals & MPTT_TW) {
		if ((uint32_t)(now_ticks - mp_tp->mpt_timewait) >=
		    mptcp_timer_interval(mptcp_tw)) {
			mptcp_cancel_all_timers(mp_tp);
			mp_tp->mpt_state = MPTCPS_CLOSED;
			(void) mptcp_close(mpte, mp_tp);
		}
	}
	resched_timer = ((mp_tp->mpt_timer_vals & (MPTT_REXMT | MPTT_TW)) != 0);
	MPT_UNLOCK(mp_tp);
	return (resched_timer);
}

uint32_t
mptcp_timer(struct mppcbinfo *mppi)
{
	struct mppcb *mpp, *tmpp;
	u_int32_t now_ticks;
	uint32_t resched_timer = 0;

	lck_mtx_assert(&mppi->mppi_lock, LCK_MTX_ASSERT_OWNED);

	now_ticks = mptcp_timer_now();
	TAILQ_FOREACH_SAFE(mpp, &mppi->mppi_pcbs, mpp_entry, tmpp) {
		struct socket *mp_so;
		struct mptses *mpte;

		mp_so = mpp->mpp_socket;
		VERIFY(mp_so != NULL);
		mpte = mptompte(mpp);
		VERIFY(mpte != NULL);
		MPTE_LOCK(mpte);
		VERIFY(mpp->mpp_flags & MPP_ATTACHED);
		
		if (mpp->mpp_flags & MPP_DEFUNCT) {
			MPTE_UNLOCK(mpte);
			continue;
		}

		if (mptcp_timer_demux(mpte, now_ticks))
			resched_timer = 1;
		MPTE_UNLOCK(mpte);
	}

	return (resched_timer);
}

void
mptcp_start_timer(struct mptcb *mp_tp, int timer_type)
{
	MPT_LOCK_ASSERT_HELD(mp_tp);

	DTRACE_MPTCP2(start__timer, struct mptcb *, mp_tp, int, timer_type);
	mptcplog((LOG_DEBUG, "%s %d\n", __func__, timer_type));

	switch (timer_type) {
	case MPTT_REXMT:
		if (MPTCP_SEQ_GEQ(mp_tp->mpt_snduna, mp_tp->mpt_sndmax)) {
			mptcp_cancel_timer(mp_tp, MPTT_REXMT);
			return;
		}
		if ((mp_tp->mpt_timer_vals & MPTT_REXMT) &&
		    mp_tp->mpt_rtseq == mp_tp->mpt_snduna)
			return;
		mp_tp->mpt_timer_vals |= MPTT_REXMT;
		mp_tp->mpt_rxtstart = mptcp_timer_now();
		mp_tp->mpt_rxtshift = 0;
		mp_tp->mpt_rtseq = mp_tp->mpt_snduna;
		break;
	case MPTT_TW:
		mp_tp->mpt_timer_vals |= MPTT_TW;
		mp_tp->mpt_timewait = mptcp_timer_now();
		break;
	case MPTT_FASTCLOSE:
		/* NO-OP */
		break;
	default:
		VERIFY(0);
		/* NOTREACHED */
	}
	mptcp_timer_sched();
}

void
mptcp_cancel_timer(struct mptcb *mp_tp, int timer_type)
{
	MPT_LOCK_ASSERT_HELD(mp_tp);

	DTRACE_MPTCP2(cancel__timer, struct mptcb *, mp_tp, int, timer_type);
	mptcplog3((LOG_DEBUG, "%s %d\n", __func__, timer_type));

	switch (timer_type) {
	case MPTT_REXMT:
		mp_tp->mpt_rxtstart = 0;
		mp_tp->mpt_rxtshift = 0;
		mp_tp->mpt_rtseq = 0;
		mp_tp->mpt_timer_vals &= ~MPTT_REXMT;
		break;
	case MPTT_TW:
		mp_tp->mpt_timewait = 0;
		mp_tp->mpt_timer_vals &= ~MPTT_TW;
		break;
	case MPTT_FASTCLOSE:
		/* NO-OP */
		break;
	default:
		break;
	}
}

void
mptcp_cancel_all_timers(struct mptcb *mp_tp)
{
	mptcp_cancel_timer(mp_tp, MPTT_REXMT);
	mptcp_cancel_timer(mp_tp, MPTT_TW);
	mptcp_cancel_timer(mp_tp, MPTT_FASTCLOSE);
}
