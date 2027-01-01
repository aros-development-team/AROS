/*
 * Copyright (C) 1982, 1986, 1993, 1994
 *	The Regents of the University of California.  All rights reserved.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met:
 * 1. Redistributions of source code must retain the above copyright
 *    notice, this list of conditions and the following disclaimer.
 * 2. Redistributions in binary form must reproduce the above copyright
 *    notice, this list of conditions and the following disclaimer in the
 *    documentation and/or other materials provided with the distribution.
 * 3. All advertising materials mentioning features or use of this software
 *    must display the following acknowledgement:
 *	This product includes software developed by the University of
 *	California, Berkeley and its contributors.
 * 4. Neither the name of the University nor the names of its contributors
 *    may be used to endorse or promote products derived from this software
 *    without specific prior written permission.
 *
 * THIS SOFTWARE IS PROVIDED BY THE REGENTS AND CONTRIBUTORS ``AS IS'' AND
 * ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 * IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
 * ARE DISCLAIMED.  IN NO EVENT SHALL THE REGENTS OR CONTRIBUTORS BE LIABLE
 * FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL
 * DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS
 * OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION)
 * HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT
 * LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY
 * OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF
 * SUCH DAMAGE.
 *
 *	@(#)tcp_var.h	8.3 (Berkeley) 4/10/94
 * $Id$
 */

#ifndef _NETINET_TCP_VAR_H_
#define _NETINET_TCP_VAR_H_
/*
 * Kernel variables for tcp.
 */

/*
 * Maximum number of SACK blocks we track per connection (RFC 2018).
 * FreeBSD uses 6; we use 4 to keep the structure compact.
 */
#define MAX_SACK_BLKS	4

/*
 * The sender's SACK scoreboard (RFC 6675): the ranges the peer has SACKed
 * above snd_una. A receiver reports at most 4 in one ACK, but with several
 * holes in a window there are more of them at a time. Each range is 8
 * bytes in every tcpcb: 32 make it 224 bytes larger than the 4 before.
 */
#define TCP_SACK_BOARD	32

/*
 * RACK (RFC 8985 section 6): when each part of what is in flight was last
 * sent. t_xmap[i] covers [the previous entry's end (t_xmap_start for the
 * first), end), in sequence order. The map is allocated when a connection
 * negotiates SACK (tcp_rack_attach()), t_xmap_len entries: tcp_rack_maplen,
 * chosen when the stack starts from the memory free then (tcp_rack_init()).
 */
struct tcp_xrec {
	tcp_seq		end;
	u_int32_t	ts;		/* tcp_ms() when last sent */
	u_short		flags;
#define	XR_RETX		0x01		/* last sent as a retransmission */
#define	XR_DELIV	0x02		/* acknowledged or SACKed */
};

struct sackblk {
	tcp_seq	start;		/* left edge (first unacknowledged byte) */
	tcp_seq	end;		/* right edge (next byte after SACK'd data) */
};

/*
 * Congestion control algorithm identifiers.
 */
#define TCP_CC_NEWRENO  0
#define TCP_CC_CUBIC    1

/*
 * HyStart++ (RFC 9406) state, for the first slow start of a connection:
 * the minimum RTT of the last round and of this one (ms; HS_INFINITY until
 * a sample), the round's end (windowEnd), the samples this round, and the
 * phase. curr_rtt is the RTT sample of the ACK being processed (0: none).
 */
struct tcp_hystart {
	u_int32_t last_min;	/* lastRoundMinRTT */
	u_int32_t cur_min;	/* currentRoundMinRTT */
	u_int32_t css_base;	/* cssBaselineMinRtt */
	u_int32_t curr_rtt;	/* currRTT */
	tcp_seq	window_end;	/* windowEnd */
	u_short	samples;	/* rttSampleCount */
	u_char	phase;		/* HS_SS, HS_CSS, HS_DONE */
	u_char	css_rounds;	/* rounds in CSS so far */
	u_char	started;	/* window_end is set */
#define HS_INFINITY	0xffffffffU
#define HS_SS		0	/* standard slow start, with delay detection */
#define HS_CSS		1	/* conservative slow start */
#define HS_DONE		2	/* standard slow start (or CA) from now on */
};

/*
 * CUBIC congestion control state (RFC 8312).
 * Embedded in struct tcpcb for each connection using CUBIC.
 */
struct cubic_state {
	u_long  wmax;           /* W_max: cwnd at last loss event (bytes) */
	u_long  epoch_start;    /* tcp_now at start of current epoch */
	u_long  origin_point;   /* W_max at epoch start for cubic fn */
	u_long  k;              /* time to reach W_max (ticks) */
	u_long  tcp_cwnd;       /* last computed CUBIC target cwnd */
	u_long  w_est;          /* TCP-friendly estimated cwnd (bytes) */
	u_long  ack_cnt;        /* bytes ACKed since last cwnd increase */
	u_short flags;          /* cubic-specific flags */
#define CUBIC_FLAG_RESET    0x0001
#define CUBIC_FLAG_FRIENDLY 0x0002
};

/*
 * Tcp control block, one per tcp; fields:
 */
struct tcpcb {
	struct  mbuf *t_segq; /* sequencing queue */
	short	t_state;		/* state of this connection */
	short	t_timer[TCPT_NTIMERS];	/* tcp timers */
	short	t_rxtshift;		/* log(2) of rexmt exp. backoff */
	int	t_rxtcur;		/* current retransmit value (ms) */
	u_int32_t t_rexmt_at;		/* when TCPT_REXMT fires (tcp_ms()) */
	short	t_dupacks;		/* consecutive dup acks recd */
	u_short	t_maxseg;		/* maximum segment size */
	u_short	t_maxopd;		/* mss plus options */
	char	t_force;		/* 1 if forcing out a byte */
	u_short	t_flags;
#define	TF_ACKNOW	0x0001		/* ack peer immediately */
#define	TF_DELACK	0x0002		/* ack, but try to delay it */
#define	TF_NODELAY	0x0004		/* don't delay packets to coalesce */
#define	TF_NOOPT	0x0008		/* don't use tcp options */
#define	TF_SENTFIN	0x0010		/* have sent FIN */
#define	TF_REQ_SCALE	0x0020		/* have/will request window scaling */
#define	TF_RCVD_SCALE	0x0040		/* other side has requested scaling */
#define	TF_REQ_TSTMP	0x0080		/* have/will request timestamps */
#define	TF_RCVD_TSTMP	0x0100		/* a timestamp was received in SYN */
#define	TF_SACK_PERMIT	0x0200		/* other side said I could SACK */
#define TF_NEEDSYN	0x0400		/* send SYN (implicit state) */
#define TF_NEEDFIN	0x0800		/* send FIN (implicit state) */
#define TF_NOPUSH	0x1000		/* don't push */
#define TF_REQ_CC	0x2000		/* have/will request CC */
#define	TF_RCVD_CC	0x4000		/* a CC was received in SYN */

/* Extended flags (t_flagsext) */
#define TF_NEWRENO	0x0001		/* use NewReno fast recovery */
#define TF_IN_FASTRECOV	0x0002		/* currently in fast recovery */
#define TF_ECN_PERMIT	0x0004		/* ECN negotiated on connection */
#define TF_ECN_SND_CWR	0x0008		/* need to send CWR */
#define TF_ECN_SND_ECE	0x0010		/* need to send ECE */
#define TF_SACK_GENERATE 0x0020		/* need to generate SACK option */
#define TF_PRR		0x0040		/* PRR engaged for this recovery */
#define TF_PMTUD_BH	0x0080		/* MSS lowered: path MTU black hole suspected */
#define TF_PMTUD_NODF	0x0100		/* IPv4: DF off after a black hole */
#define TF_ECN_SYN	0x0200		/* our SYN asked for ECN */
#define TF_PTO		0x0400		/* TCPT_REXMT is the loss probe timeout (RFC 8985) */
#define TF_TLP		0x0800		/* a loss probe is out, up to t_tlp_end */
#define TF_UNDO		0x1000		/* the last recovery may prove needless (D-SACKs) */

	struct	tcphdr *t_template;	/* skeletal TCP header for transmit */
	struct	inpcb *t_inpcb;		/* back pointer to internet pcb */
/*
 * The following fields are used as in the protocol specification.
 * See RFC783, Dec. 1981, page 21.
 */
/* send sequence variables */
	tcp_seq	snd_una;		/* send unacknowledged */
	tcp_seq	snd_nxt;		/* send next */
	tcp_seq	snd_up;			/* send urgent pointer */
	tcp_seq	snd_wl1;		/* window update seg seq number */
	tcp_seq	snd_wl2;		/* window update seg ack number */
	tcp_seq	iss;			/* initial send sequence number */
	u_long	snd_wnd;		/* send window */
	tcp_seq	snd_recover;		/* for use in NewReno Fast Recovery */
/* NewReno / SACK / ECN state */
	u_short	t_flagsext;		/* extended flags (TF_NEWRENO etc.) */
	u_short	t_num_sack_blks;	/* number of valid SACK blocks */
	struct sackblk t_sack_blks[TCP_SACK_BOARD]; /* the SACK scoreboard */
	struct sackblk t_dsack_blks[MAX_SACK_BLKS]; /* SACK blocks to send */
	u_short	t_num_dsack_blks;	/* number of SACK blocks to send */
	tcp_seq	snd_fack;		/* forward ACK - highest SACKed seq */
	u_long	snd_awnd;		/* adjusted cwnd during SACK recovery */
/* receive sequence variables */
	u_long	rcv_wnd;		/* receive window */
	tcp_seq	rcv_nxt;		/* receive next */
	tcp_seq	rcv_up;			/* receive urgent pointer */
	tcp_seq	irs;			/* initial receive sequence number */
/*
 * Additional variables for this implementation.
 */
/* receive variables */
	tcp_seq	rcv_adv;		/* advertised window */
/* retransmit variables */
	tcp_seq	snd_max;		/* highest sequence number sent;
					 * used to recognize retransmits
					 */
/* congestion control (for slow start, source quench, retransmit after loss) */
	u_long	snd_cwnd;		/* congestion-controlled window */
	u_long	snd_ssthresh;		/* snd_cwnd size threshhold for
					 * for slow start exponential to
					 * linear switch
					 */
/*
 * transmit timing stuff.  See below for scale of srtt and rttvar.
 * "Variance" is actually smoothed difference.
 */
	short	t_idle;			/* inactivity time */
	u_int32_t t_rtttime;		/* when t_rtseq was sent (tcp_ms()); 0: none */
	tcp_seq	t_rtseq;		/* sequence number being timed */
	int	t_srtt;			/* smoothed round-trip time (ms, scaled) */
	int	t_rttvar;		/* variance in round-trip time (ms, scaled) */
	int	t_rttmin;		/* minimum retransmit value (ms) */
	u_long	max_sndwnd;		/* largest window peer has offered */

/* out-of-band data */
	char	t_oobflags;		/* have some */
	char	t_iobc;			/* input character */
#define	TCPOOB_HAVEDATA	0x01
#define	TCPOOB_HADDATA	0x02
	short	t_softerror;		/* possible error not yet reported */

/* RFC 1323 variables */
	u_char	snd_scale;		/* window scaling for send window */
	u_char	rcv_scale;		/* window scaling for recv window */
	u_char	request_r_scale;	/* pending window scaling */
	u_char	requested_s_scale;
	u_long	ts_recent;		/* timestamp echo data */
	u_long	ts_recent_age;		/* when last updated */
	tcp_seq	last_ack_sent;
/* RFC 1644 variables */
	tcp_cc	cc_send;		/* send connection count */
	tcp_cc	cc_recv;		/* receive connection count */
	u_long	t_duration;		/* connection duration */

/* Congestion control algorithm state */
	u_char	t_cc_algo;		/* CC algorithm (TCP_CC_NEWRENO/CUBIC) */
	struct	cubic_state t_cubic;	/* CUBIC algorithm state (RFC 8312) */
	struct	tcp_hystart t_hystart;	/* HyStart++ (RFC 9406) */

/*
 * ECN (RFC 3168): sequence marker used to limit the congestion-window
 * reduction triggered by an echoed ECE to at most once per window of
 * data.  Only consulted for ECN-capable connections (TF_ECN_PERMIT).
 */
	tcp_seq	snd_ecn_recover;	/* highest seq at last ECN cwnd cut */

/*
 * PRR (RFC 6937) proportional rate reduction state.  These fields are
 * only touched while a connection is in fast recovery with PRR engaged
 * (TF_PRR); they are inert for every other connection.
 */
	u_long	snd_prr_out;		/* bytes sent since recovery start */
	u_long	snd_prr_delivered;	/* bytes delivered since recovery start */
	u_long	snd_prr_recover_fs;	/* FlightSize at recovery entry */
	tcp_seq	snd_prr_hiack;		/* highest ack accounted for delivery */
	u_long	snd_sacked;		/* bytes SACKed above snd_una (RFC 6675) */

/*
 * Path MTU black-hole detection (RFC 2923 section 2.1, as FreeBSD's
 * tcp_pmtud_blackhole_detect): the MSS before it was lowered, given back
 * when the smaller segments are lost too.
 */
	u_short	t_pmtud_saved_maxseg;
	u_short	t_pmtud_saved_maxopd;

/*
 * Keepalive per connection (TCP_KEEPINIT, TCP_KEEPIDLE, TCP_KEEPINTVL,
 * TCP_KEEPCNT, as FreeBSD): slow ticks, or a count; 0 is the system value.
 */
	int	t_keepinit;
	int	t_keepidle;
	int	t_keepintvl;
	int	t_keepcnt;

/*
 * TCP_USER_TIMEOUT (RFC 5482, as Linux): how long data may stay sent and
 * unacknowledged, or waiting on a zero window, before the connection is
 * dropped; 0 is off. t_acktime is tcp_now when that wait began or last made
 * progress, 0 while nothing waits.
 */
	u_int	t_uto_ms;
	u_long	t_acktime;

/*
 * Challenge ACKs (RFC 5961 section 7): how many this connection has sent
 * since t_challenge_time (tcp_now), to send at most TCP_CHALLENGE_MAX a
 * second.
 */
	u_long	t_challenge_time;
	u_int	t_challenge_cnt;

/*
 * ACKs sent for segments dropped (dropafterack), counted as the challenge
 * ACKs are, so that two ends out of step do not answer each other's ACKs
 * for ever (an ACK war; FreeBSD's tcp_ack_war_check()).
 */
	u_long	t_ackwar_time;
	u_int	t_ackwar_cnt;

/*
 * What this connection adds to tcp_now in its TSval (RFC 7323 section 5.4).
 */
	u_int32_t t_ts_offset;

/*
 * Loss recovery with SACK (RFC 6675): the highest sequence number
 * retransmitted in this recovery (HighRxt), so that a hole goes once.
 */
	tcp_seq	snd_highrxt;

/*
 * Receive buffer autosizing (SB_AUTOSIZE): what arrived in order since
 * t_rfbuf_ts (tcp_ms(); 0: no period running).
 */
	u_int32_t t_rfbuf_ts;
	u_long	t_rfbuf_cnt;
	u_long	t_autobuf;		/* its share of tcp_autobuf_used (pool bytes) */

/* Tail Loss Probe (RFC 8985 section 7): where the probe's data ends */
	tcp_seq	t_tlp_end;

/* RACK (RFC 8985 section 6), tcp_rack.c */
	struct tcp_xrec *t_xmap;		/* NULL: no RACK on this connection */
	tcp_seq	t_xmap_start;
	u_short	t_xmap_n;
	u_short	t_xmap_len;		/* entries t_xmap holds */
	u_char	t_rack_reord;		/* reordering seen on this connection */
	u_char	t_rack_mult;		/* reo_wnd multiplier, grown by D-SACKs */
	u_int32_t t_rack_ts;		/* RACK.xmit_ts: latest send time delivered */
	tcp_seq	t_rack_end;		/* RACK.end_seq */
	u_int32_t t_rack_rtt;		/* RACK.rtt (ms) */
	u_int32_t t_rack_minrtt;	/* least RACK.rtt (ms; 0: none) */
	tcp_seq	t_rack_lost;		/* the holes below it are lost */

/* Undoing a needless recovery (RFC 3708 with D-SACK, as Linux): cwnd and
 * ssthresh before it, and the bytes it retransmitted that no D-SACK has
 * reported yet */
	u_long	t_undo_cwnd;
	u_long	t_undo_ssthresh;
	long	t_undo_bytes;

/* TUBA stuff */
	caddr_t	t_tuba_pcb;		/* next level down pcb for TCP over z */
};

/*
 * Structure to hold TCP options that are only used during segment
 * processing (in tcp_input), but not held in the tcpcb.
 * It's basically used to reduce the number of parameters
 * to tcp_dooptions.
 */
struct tcpopt {
	u_int32_t	to_flag;		/* which options are present */
#define TOF_TS		0x0001		/* timestamp */
#define TOF_CC		0x0002		/* CC and CCnew are exclusive */
#define TOF_CCNEW	0x0004
#define	TOF_CCECHO	0x0008
#define TOF_SACK_PERMITTED 0x0010	/* SACK permitted (SYN only) */
#define TOF_SACK	0x0020		/* SACK block(s) present */
	u_int32_t	to_tsval;
	u_int32_t	to_tsecr;
	tcp_cc	to_cc;		/* holds CC or CCnew */
	tcp_cc	to_ccecho;
	int		to_nsacks;		/* number of SACK blocks */
	struct sackblk	to_sacks[MAX_SACK_BLKS]; /* parsed SACK blocks */
};

/*
 * The TAO cache entry which is stored in the protocol family specific
 * portion of the route metrics.
 */
struct rmxp_tao {
	tcp_cc	tao_cc;			/* latest CC in valid SYN */
	tcp_cc	tao_ccsent;		/* latest CC sent to peer */
	u_short	tao_mssopt;		/* peer's cached MSS */
#ifdef notyet
	u_short	tao_flags;		/* cache status flags */
#define	TAOF_DONT	0x0001		/* peer doesn't understand rfc1644 */
#define	TAOF_OK		0x0002		/* peer does understand rfc1644 */
#define	TAOF_UNDEF	0		/* we don't know yet */
#endif /* notyet */
};
#define rmx_taop(r)	((struct rmxp_tao *)(r).rmx_filler)

#define	intotcpcb(ip)	((struct tcpcb *)(ip)->inp_ppcb)
#define	sototcpcb(so)	(intotcpcb(sotoinpcb(so)))

/*
 * The smoothed round-trip time and estimated variance are kept in
 * milliseconds (tcp_ms()), as fixed point numbers scaled by the values
 * below, as in FreeBSD: srtt with 5 bits to the right of the binary
 * point, rttvar with 4. The gains are RFC 6298's, alpha 1/8 and beta 1/4
 * (TCP_DELTA_SHIFT is the precision kept for the difference).
 */
#define	TCP_RTT_SCALE		32	/* multiplier for srtt; 5 bits frac. */
#define	TCP_RTT_SHIFT		5	/* shift for srtt; 5 bits frac. */
#define	TCP_RTTVAR_SCALE	16	/* multiplier for rttvar; 4 bits */
#define	TCP_RTTVAR_SHIFT	4	/* shift for rttvar; 4 bits */
#define	TCP_DELTA_SHIFT		2	/* see tcp_xmit_timer() */

/*
 * The retransmission timeout, RFC 6298 section 2.3: SRTT + max(G,
 * 4 * RTTVAR), G the timer's granularity (TCP_FASTHZ_MS; the timer runs on
 * the fast timeout). Never below the minimum, t_rttmin: it is this value
 * that a retransmission doubles (section 5.5), as in FreeBSD. The caller
 * bounds it above (TCPTV_REXMTMAX_MS).
 */
#define	TCP_REXMTVAL(tp) \
	MAX((tp)->t_rttmin, ((tp)->t_srtt >> TCP_RTT_SHIFT) + \
	    MAX(TCP_FASTHZ_MS, (tp)->t_rttvar >> (TCP_RTTVAR_SHIFT - 2)))

/* XXX
 * We want to avoid doing m_pullup on incoming packets but that
 * means avoiding dtom on the tcp reassembly code.  That in turn means
 * keeping an mbuf pointer in the reassembly queue (since we might
 * have a cluster).  As a quick hack, the source & destination
 * port numbers (which are no longer needed once we've located the
 * tcpcb) are overlayed with an mbuf pointer.
 */
#define REASS_MBUF(ti) (*(struct mbuf **)&((ti)->ti_t))

/*
 * TCP statistics.
 * Many of these should be kept per connection,
 * but that's inconvenient at the moment.
 */
struct	tcpstat {
	u_long	tcps_connattempt;	/* connections initiated */
	u_long	tcps_accepts;		/* connections accepted */
	u_long	tcps_connects;		/* connections established */
	u_long	tcps_drops;		/* connections dropped */
	u_long	tcps_conndrops;		/* embryonic connections dropped */
	u_long	tcps_closed;		/* conn. closed (includes drops) */
	u_long	tcps_segstimed;		/* segs where we tried to get rtt */
	u_long	tcps_rttupdated;	/* times we succeeded */
	u_long	tcps_delack;		/* delayed acks sent */
	u_long	tcps_timeoutdrop;	/* conn. dropped in rxmt timeout */
	u_long	tcps_rexmttimeo;	/* retransmit timeouts */
	u_long	tcps_persisttimeo;	/* persist timeouts */
	u_long	tcps_keeptimeo;		/* keepalive timeouts */
	u_long	tcps_keepprobe;		/* keepalive probes sent */
	u_long	tcps_keepdrops;		/* connections dropped in keepalive */

	u_long	tcps_sndtotal;		/* total packets sent */
	u_long	tcps_sndpack;		/* data packets sent */
	u_long	tcps_sndbyte;		/* data bytes sent */
	u_long	tcps_sndrexmitpack;	/* data packets retransmitted */
	u_long	tcps_sndrexmitbyte;	/* data bytes retransmitted */
	u_long	tcps_sndacks;		/* ack-only packets sent */
	u_long	tcps_sndprobe;		/* window probes sent */
	u_long	tcps_sndurg;		/* packets sent with URG only */
	u_long	tcps_sndwinup;		/* window update-only packets sent */
	u_long	tcps_sndctrl;		/* control (SYN|FIN|RST) packets sent */

	u_long	tcps_rcvtotal;		/* total packets received */
	u_long	tcps_rcvpack;		/* packets received in sequence */
	u_long	tcps_rcvbyte;		/* bytes received in sequence */
	u_long	tcps_rcvbadsum;		/* packets received with ccksum errs */
	u_long	tcps_rcvbadoff;		/* packets received with bad offset */
	u_long	tcps_rcvshort;		/* packets received too short */
	u_long	tcps_rcvduppack;	/* duplicate-only packets received */
	u_long	tcps_rcvdupbyte;	/* duplicate-only bytes received */
	u_long	tcps_rcvpartduppack;	/* packets with some duplicate data */
	u_long	tcps_rcvpartdupbyte;	/* dup. bytes in part-dup. packets */
	u_long	tcps_rcvoopack;		/* out-of-order packets received */
	u_long	tcps_rcvoobyte;		/* out-of-order bytes received */
	u_long	tcps_rcvpackafterwin;	/* packets with data after window */
	u_long	tcps_rcvbyteafterwin;	/* bytes rcvd after window */
	u_long	tcps_rcvafterclose;	/* packets rcvd after "close" */
	u_long	tcps_rcvwinprobe;	/* rcvd window probe packets */
	u_long	tcps_rcvdupack;		/* rcvd duplicate acks */
	u_long	tcps_rcvacktoomuch;	/* rcvd acks for unsent data */
	u_long	tcps_rcvackpack;	/* rcvd ack packets */
	u_long	tcps_rcvackbyte;	/* bytes acked by rcvd acks */
	u_long	tcps_rcvwinupd;		/* rcvd window update packets */
	u_long	tcps_pawsdrop;		/* segments dropped due to PAWS */
	u_long	tcps_predack;		/* times hdr predict ok for acks */
	u_long	tcps_preddat;		/* times hdr predict ok for data pkts */
	u_long	tcps_pcbcachemiss;
/* SACK / NewReno / ECN statistics */
	u_long	tcps_sack_recovery;	/* times SACK recovery entered */
	u_long	tcps_sack_rexmits;	/* SACK retransmits sent */
	u_long	tcps_sack_rexmit_bytes;	/* SACK retransmit bytes */
	u_long	tcps_newreno_partial;	/* NewReno partial ACKs */
	u_long	tcps_ecn_ce;		/* ECN CE packets received */
	u_long	tcps_ecn_ece;		/* ECN ECE flags sent */
	u_long	tcps_ecn_cwr;		/* ECN CWR flags sent */
/* SYN cookie statistics */
	u_long	tcps_sc_sendcookie;	/* SYN cookies sent */
	u_long	tcps_sc_recvcookie;	/* SYN cookies validated */
	u_long	tcps_sc_badcookie;	/* SYN cookies failed validation */
/* SYN cache statistics */
	u_long	tcps_sc_added;		/* entries added to the syncache */
	u_long	tcps_sc_completed;	/* connections completed from syncache */
	u_long	tcps_sc_retransmitted;	/* syncache SYN-ACK retransmits */
	u_long	tcps_sc_dupsyn;		/* duplicate SYNs for an entry */
	u_long	tcps_sc_bucketoverflow;	/* bucket overflows (oldest dropped) */
	u_long	tcps_sc_timeout;	/* entries timed out (never completed) */
	u_long	tcps_sc_reset;		/* entries removed by RST */
	u_long	tcps_sc_zonefail;	/* entry allocation failures */
	u_long	tcps_sc_aborted;	/* completions aborted (listen full) */
	u_long	tcps_rcvackwar;		/* ACKs for dropped segments not sent (rate) */
};

/*
 * Names for TCP sysctl objects
 */
#define	TCPCTL_DO_RFC1323	1	/* use RFC-1323 extensions */
#define	TCPCTL_DO_RFC1644	2	/* use RFC-1644 extensions */
#define	TCPCTL_MSSDFLT		3	/* MSS default */
#define TCPCTL_STATS		4	/* statistics (read-only) */
#define	TCPCTL_RTTDFLT		5	/* default RTT estimate */
#define	TCPCTL_KEEPIDLE		6	/* keepalive idle timer */
#define	TCPCTL_KEEPINTVL	7	/* interval to send keepalives */
#define	TCPCTL_SENDSPACE	8	/* send buffer space */
#define	TCPCTL_RECVSPACE	9	/* receive buffer space */
#define	TCPCTL_PMTUD		10	/* IPv4 path MTU discovery (DF) */
#define	TCPCTL_PMTUD_BLACKHOLE	11	/* path MTU black-hole detection */
#define	TCPCTL_ECN		12	/* ECN: 0 off, 1 ask and accept, 2 accept */
#define	TCPCTL_PRR		13	/* proportional rate reduction (RFC 6937) */
#define	TCPCTL_REXMIT_MIN	14	/* minimum retransmission timeout (ms) */
#define	TCPCTL_ABC_L		15	/* slow start: at most L * SMSS per ACK (RFC 3465) */
#define	TCPCTL_HYSTART		16	/* HyStart++ in the first slow start (RFC 9406) */
#define	TCPCTL_MINMSS		17	/* the least MSS a connection takes */
#define	TCPCTL_SENDBUF_MAX	18	/* send buffer autosizing ceiling (0: off) */
#define	TCPCTL_RECVBUF_MAX	19	/* receive buffer autosizing ceiling (0: off) */
#define	TCPCTL_TLP		20	/* tail loss probe (RFC 8985 section 7) */
#define	TCPCTL_RACK		21	/* RACK loss detection (RFC 8985 section 6) */
#define TCPCTL_MAXID		22

#define TCPCTL_NAMES { \
	{ 0, 0 }, \
	{ "rfc1323", CTLTYPE_INT }, \
	{ "rfc1644", CTLTYPE_INT }, \
	{ "mssdflt", CTLTYPE_INT }, \
	{ "stats", CTLTYPE_STRUCT }, \
	{ "rttdflt", CTLTYPE_INT }, \
	{ "keepidle", CTLTYPE_INT }, \
	{ "keepintvl", CTLTYPE_INT }, \
	{ "sendspace", CTLTYPE_INT }, \
	{ "recvspace", CTLTYPE_INT }, \
	{ "pmtud", CTLTYPE_INT }, \
	{ "pmtud_blackhole", CTLTYPE_INT }, \
	{ "ecn", CTLTYPE_INT }, \
	{ "prr", CTLTYPE_INT }, \
	{ "rexmit_min", CTLTYPE_INT }, \
	{ "abc_l", CTLTYPE_INT }, \
	{ "hystart", CTLTYPE_INT }, \
	{ "minmss", CTLTYPE_INT }, \
	{ "sendbuf_max", CTLTYPE_INT }, \
	{ "recvbuf_max", CTLTYPE_INT }, \
	{ "tlp", CTLTYPE_INT }, \
	{ "rack", CTLTYPE_INT }, \
}

#ifdef KERNEL
/*
 * The TCP header of a segment in an mbuf. struct tcphdr is packed, so
 * through a plain pointer to it the compiler must assume any address and,
 * on machines that cannot read a word from an odd one (the 68000), fetches
 * and stores every 16- and 32-bit field a byte at a time: some 120 cycles
 * more for each th_seq or th_ack. The header of a segment is even-aligned
 * - the network header in front of it starts at an even address of its
 * mbuf and is a multiple of 4 bytes long, and what TCP builds starts at
 * such a place - and this type says so. (struct tcpiphdr said the same
 * for the code that was here before.) Needs <netinet/tcp.h> first.
 */
typedef struct tcphdr tcp_ahdr_t __attribute__((__aligned__(2)));

extern	struct inpcbhead tcb;		/* head of queue of active tcpcb's */
extern	struct inpcbinfo tcbinfo;
extern	struct tcpstat tcpstat;	/* tcp statistics */
extern	int tcp_do_rfc1323;	/* XXX */
extern	int tcp_do_rfc1644;	/* XXX */
/* a connection's keepalive values: its own, else the system's */
#define TP_KEEPINIT(tp)	((tp)->t_keepinit ? (tp)->t_keepinit : TCPTV_KEEP_INIT)
#define TP_KEEPIDLE(tp)	((tp)->t_keepidle ? (tp)->t_keepidle : tcp_keepidle)
#define TP_KEEPINTVL(tp)	((tp)->t_keepintvl ? (tp)->t_keepintvl : tcp_keepintvl)
#define TP_KEEPCNT(tp)	((tp)->t_keepcnt ? (tp)->t_keepcnt : TCPTV_KEEPCNT)
/* count x interval, as far as the 16-bit timers and the saturating idle
 * counter reach: below 32767, so a connection idle that long is past it */
#define TP_MAXIDLE(tp)	(TP_KEEPCNT(tp) * TP_KEEPINTVL(tp) > 32766 ? 32766 : \
			 TP_KEEPCNT(tp) * TP_KEEPINTVL(tp))
/* TCP_USER_TIMEOUT in slow ticks, rounded up */
/* (divided first: no overflow of a large timeout on 32-bit targets) */
#define TP_UTO_TICKS(tp)	((tp)->t_uto_ms / (1000 / PR_SLOWHZ) + \
			 ((tp)->t_uto_ms % (1000 / PR_SLOWHZ) != 0))
/* data now waits for an ACK or a window: the user timeout runs from here */
#define TCP_UTO_START(tp)	do { if((tp)->t_acktime == 0) (tp)->t_acktime = tcp_now ? tcp_now : 1; } while(0)
/* an ACK took snd_una forward: progress, or nothing left waiting */
#define TCP_UTO_PROGRESS(tp)	((tp)->t_acktime = ((tp)->snd_una == (tp)->snd_max) ? 0 : (tcp_now ? tcp_now : 1))
/* the user timeout has run out */
#define TCP_UTO_EXPIRED(tp)	((tp)->t_uto_ms != 0 && (tp)->t_acktime != 0 && \
				 tcp_now - (tp)->t_acktime >= TP_UTO_TICKS(tp))
/* the largest keepalive time a 16-bit slow-tick timer holds, in seconds */
#define TCP_KEEP_MAXSECS	(32767 / PR_SLOWHZ)
extern	int tcp_do_pmtud;		/* IPv4 path MTU discovery */
extern	int tcp_do_pmtud_blackhole;	/* black-hole detection */
extern	u_long tcp_now;		/* for RFC 1323 timestamps */
extern	int tcp_rttdflt;	/* initial retransmission timeout (s) */
extern	int tcp_rexmit_min;	/* minimum retransmission timeout (ms) */
extern	int tcp_abc_l;		/* slow start byte counting limit (RFC 3465) */
extern	int tcp_do_hystart;	/* HyStart++ (RFC 9406) */
extern	int tcp_minmss;		/* the least MSS (TCP_MINMSS) */
/* the least MSS a connection uses: tcp_minmss, never below 64 bytes */
#define	TCP_MSS_FLOOR	(tcp_minmss > 64 ? tcp_minmss : 64)
extern	int tcp_do_tlp;		/* tail loss probe (RFC 8985) */
extern	int tcp_do_rack;	/* RACK loss detection (RFC 8985) */
extern	int tcprexmtthresh;	/* DupThresh */
extern	u_long tcp_autosndbuf_max;	/* send buffer autosizing ceiling */
extern	u_long tcp_autorcvbuf_max;	/* receive buffer autosizing ceiling */
#define	TCP_AUTOSNDBUF_INC	(16 * 1024)	/* send buffer autosizing step */
extern  u_short tcp_lastport;	/* last assigned port */
extern	int tcp_do_sack;	/* enable SACK (RFC 2018) */
extern	int tcp_do_newreno;	/* enable NewReno (RFC 3782) */
extern	int tcp_do_ecn;		/* enable ECN (RFC 3168) */
extern	int tcp_do_prr;		/* enable PRR (RFC 6937) */

int	 tcp_attach __P((struct socket *));
void	 tcp_canceltimers __P((struct tcpcb *));
struct tcpcb *
	 tcp_close __P((struct tcpcb *));
int	 tcp_connect __P((struct tcpcb *, struct mbuf *));
int	 tcp_ctloutput __P((int, struct socket *, int, int, struct mbuf **));
struct tcpcb *
	 tcp_disconnect __P((struct tcpcb *));
struct tcpcb *
	 tcp_drop __P((struct tcpcb *, int));
void	 tcp_dooptions __P((struct tcpcb *,
	    u_char *, int, struct tcphdr *, struct tcpopt *));
void	 tcp_drain __P((void));
void	 tcp_fasttimo __P((void));
struct rmxp_tao *
	 tcp_gettaocache __P((struct inpcb *));
void	 tcp_init __P((void));
struct inetfamily;
struct inctlparam;
/* a segment, its network header still in front (hlen bytes), from the
 * family it arrived by */
void	 tcp_input __P((struct mbuf *, int, const struct inetfamily *));
/* what a family's ICMP says about a segment sent (netinet/inetfamily.h) */
void	 tcp_ctlnotify __P((int, const struct inctlparam *));
void	 tcp_mss __P((struct tcpcb *, int));
int	 tcp_mssopt __P((struct tcpcb *));
struct tcpcb *
	 tcp_newtcpcb __P((struct inpcb *));
void	 tcp_notify __P((struct inpcb *, int));
int	 tcp_output __P((struct tcpcb *));
void	 tcp_pulloutofband __P((struct socket *,
	    struct tcphdr *, struct mbuf *));
void	 tcp_quench __P((struct inpcb *, int));
int	 tcp_reass __P((struct tcpcb *, struct tcphdr *, int, struct mbuf *));
void	 tcp_reass_flush __P((struct tcpcb *));
void	 tcp_respond __P((struct tcpcb *, const struct inetfamily *,
	    const void *, const void *, tcp_ahdr_t *, struct mbuf *,
	    tcp_seq, tcp_seq, int));
void	 tcp_setpersist __P((struct tcpcb *));
void	 tcp_slowtimo __P((void));
struct tcphdr *
	 tcp_template __P((struct tcpcb *));
struct tcpcb *
	 tcp_timers __P((struct tcpcb *, int));
struct tcpiphdr;	/* only tcp_debug.c still has one */
void	 tcp_trace __P((int, int, struct tcpcb *, struct tcpiphdr *, int));
struct tcpcb *
	 tcp_usrclosed __P((struct tcpcb *));
int	 tcp_usrreq __P((struct socket *,
	    int, struct mbuf *, struct mbuf *, struct mbuf *));
void	 tcp_xmit_timer __P((struct tcpcb *, int));
void	 tcp_rto_after_syn __P((struct tcpcb *));
u_int32_t tcp_ms __P((void));
u_long	 tcp_ss_incr __P((struct tcpcb *, u_int));
void	 tcp_hystart_init __P((struct tcpcb *));
int	 tcp_autobuf_grow __P((struct tcpcb *, struct sockbuf *, u_long, u_long));
void	 tcp_autobuf_init __P((void));
u_long	 tcp_autobuf_pool __P((void));
u_long	 tcp_autobuf_one __P((void));
void	 tcp_autobuf_release __P((struct tcpcb *));
void	 tcp_tlp_arm __P((struct tcpcb *));
void	 tcp_timer_want __P((u_int32_t));
u_int32_t tcp_rexmt_due __P((int *));
int	 tcp_rack_on __P((const struct tcpcb *));
void	 tcp_rack_init __P((void));
void	 tcp_rack_attach __P((struct tcpcb *));
void	 tcp_rack_detach __P((struct tcpcb *));
void	 tcp_rack_sent __P((struct tcpcb *, tcp_seq, tcp_seq, int));
void	 tcp_rack_ack __P((struct tcpcb *, const struct tcpopt *, tcp_seq));
void	 tcp_rack_reset __P((struct tcpcb *));
int	 tcp_dsack_block __P((const struct tcpopt *, tcp_seq, struct sackblk *));
int	 tcp_rscale __P((struct socket *));
#endif /* KERNEL */

#endif /* _NETINET_TCP_VAR_H_ */
