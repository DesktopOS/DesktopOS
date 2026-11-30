/*
 * The simulated radios and the medium they share. A driver in the sense net80211 expects: it
 * tunes channels, transmits what net80211 queues, encrypting in software, passes what it receives
 * to ieee80211_input, steps scans along and, for an access point, sends beacons. The medium
 * delivers a frame to every other running radio tuned to the sender's channel and in range, on its
 * own task queue, so a radio's transmission never runs another radio's input inside it. See
 * sim.h and drivers/wireless.md.
 */
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/malloc.h>
#include <sys/mbuf.h>
#include <sys/socket.h>
#include <sys/sockio.h>
#include <sys/task.h>
#include <sys/timeout.h>

#include <net/if.h>
#include <net/if_media.h>
#include <netinet/in.h>
#include <netinet/if_ether.h>

#include <net80211/ieee80211_var.h>

#include "bsd.h"
#include "wlan.h"
#include "sim.h"

#define SIM_RADIOS 8

/*
 * How long a scan listens on each channel: past a beacon interval, so it hears access points that
 * answer no probe, a hidden one's to a probe without its name, and every access point's during a
 * background scan, which does not probe. A probe request from a joined station would arm net80211's
 * management timer, which reads an unanswered one as the access point gone.
 */
#define SIM_DWELL_MSEC 120

/* A beacon every 100 time units, which net80211 calls 100 ms. */
#define SIM_BEACON_MSEC 100

#define SIM_SIGNAL_DEFAULT (-50)

struct sim_radio {
  struct ieee80211com ic; /* first, as net80211 casts the interface to it */
  int index;
  int access_point;
  int (*newstate)(struct ieee80211com *, enum ieee80211_state, int);

  /* The channel the radio sends and listens on. */
  struct ieee80211_channel *tuned;

  /* An access point's channel, which it starts on without scanning. */
  struct ieee80211_channel *home;

  struct timeout scan_to;
  struct timeout beacon_to;

  /*
   * The scan count of the scan of every channel under way, or -1 before the first, and whether
   * the layer limited it to `scan_limit`'s channels (bsd_wlan_take_scan_limit).
   */
  int scan_pass;
  int scan_limited;
  uint8_t scan_limit[BSD_WLAN_CHANNEL_BYTES];

  /* A joined station's background scan: the next channel to listen on, or -1 when none runs. */
  struct timeout bgscan_to;
  int bgscan_next;

  /* A station's last beacon from its access point, in uptime nanoseconds. */
  uint64_t last_beacon;

  /* The kill switch holds the radio off: it does not start, as iwm's does not. */
  int killed;
};

struct sim_frame {
  TAILQ_ENTRY(sim_frame) sf_entry;
  struct mbuf *sf_m;
  int sf_to;
  int16_t sf_signal;
  /* The channel it was sent on, which the receiver must still be tuned to. */
  uint32_t sf_frequency;
};

static struct sim_radio *sim_radios[SIM_RADIOS];
static int16_t sim_signals[SIM_RADIOS][SIM_RADIOS];
static TAILQ_HEAD(, sim_frame) sim_medium = TAILQ_HEAD_INITIALIZER(sim_medium);
static struct taskq *sim_tq;
static struct task sim_medium_task;
static struct ifnet *sim_the_station;

static const uint16_t sim_channels[] = {1, 6, 11, 36, 40, 44, 48};

static void sim_deliver(void *argument);

static int sim_running(const struct sim_radio *r) {
  return r != NULL && (r->ic.ic_if.if_flags & IFF_RUNNING);
}

/* Hands a frame to every other running radio on the sender's channel and in range. Consumes it. */
static void sim_send(struct sim_radio *from, struct mbuf *m) {
  ++from->ic.ic_if.if_opackets;
  for (int i = 0; i < SIM_RADIOS; ++i) {
    struct sim_radio *to = sim_radios[i];
    int16_t signal = sim_signals[from->index][i];
    if (to == from || !sim_running(to) || signal == 0 || to->tuned == NULL || from->tuned == NULL ||
        to->tuned->ic_freq != from->tuned->ic_freq) {
      continue;
    }
    struct mbuf *copy = m_dup_pkt(m, 0, M_DONTWAIT);
    if (copy == NULL) {
      continue;
    }
    struct sim_frame *frame = malloc(sizeof(*frame), M_DEVBUF, M_NOWAIT | M_ZERO);
    if (frame == NULL) {
      m_freem(copy);
      continue;
    }
    frame->sf_m = copy;
    frame->sf_to = i;
    frame->sf_signal = signal;
    frame->sf_frequency = from->tuned->ic_freq;
    TAILQ_INSERT_TAIL(&sim_medium, frame, sf_entry);
  }
  m_freem(m);
  task_add(sim_tq, &sim_medium_task);
}

static void sim_receive(struct sim_radio *r, struct mbuf *m, int16_t signal) {
  struct ieee80211com *ic = &r->ic;
  struct ifnet *ifp = &ic->ic_if;

  if (m->m_len < (int)sizeof(struct ieee80211_frame_min) &&
      (m = m_pullup(m, sizeof(struct ieee80211_frame_min))) == NULL) {
    return;
  }
  struct ieee80211_frame *wh = mtod(m, struct ieee80211_frame *);

  /* What hardware filters: frames for another station. */
  if (!IEEE80211_IS_MULTICAST(wh->i_addr1) && !IEEE80211_ADDR_EQ(wh->i_addr1, ic->ic_myaddr)) {
    m_freem(m);
    return;
  }

  if (ic->ic_opmode == IEEE80211_M_STA) {
    if ((wh->i_fc[0] & (IEEE80211_FC0_TYPE_MASK | IEEE80211_FC0_SUBTYPE_MASK)) ==
            (IEEE80211_FC0_TYPE_MGT | IEEE80211_FC0_SUBTYPE_BEACON) &&
        ic->ic_bss != NULL && IEEE80211_ADDR_EQ(wh->i_addr3, ic->ic_bss->ni_bssid)) {
      r->last_beacon = nsecuptime();
    }
    bsd_wlan_observe(ifp, m);
  }

  struct ieee80211_rxinfo rxi;
  memset(&rxi, 0, sizeof(rxi));
  rxi.rxi_rssi = signal;
  rxi.rxi_chan = (uint8_t)ieee80211_chan2ieee(ic, r->tuned);
  struct ieee80211_node *ni = ieee80211_find_rxnode(ic, wh);
  ieee80211_input(ifp, m, ni, &rxi);
  ieee80211_release_node(ic, ni);
}

static void sim_deliver(void *argument) {
  (void)argument;
  struct sim_frame *frame;
  while ((frame = TAILQ_FIRST(&sim_medium)) != NULL) {
    TAILQ_REMOVE(&sim_medium, frame, sf_entry);
    struct sim_radio *r = sim_radios[frame->sf_to];
    if (sim_running(r) && r->tuned != NULL && r->tuned->ic_freq == frame->sf_frequency) {
      sim_receive(r, frame->sf_m, frame->sf_signal);
    } else {
      m_freem(frame->sf_m);
    }
    free(frame, M_DEVBUF, sizeof(*frame));
  }
}

/* Encrypts a frame net80211 marked protected, as hardware without crypto offload has the host. */
static void sim_output(struct sim_radio *r, struct mbuf *m, struct ieee80211_node *ni) {
  struct ieee80211com *ic = &r->ic;
  struct ieee80211_frame *wh = mtod(m, struct ieee80211_frame *);
  if (wh->i_fc[1] & IEEE80211_FC1_PROTECTED) {
    struct ieee80211_key *k = ieee80211_get_txkey(ic, wh, ni);
    if ((m = ieee80211_encrypt(ic, m, k)) == NULL) {
      ++ic->ic_if.if_oerrors;
      goto done;
    }
  }
  sim_send(r, m);
done:
  if (ni != NULL) {
    ieee80211_release_node(ic, ni);
  }
}

static void sim_start(struct ifnet *ifp) {
  struct sim_radio *r = ifp->if_softc;
  struct ieee80211com *ic = &r->ic;
  struct ieee80211_node *ni;
  struct mbuf *m;

  if (!(ifp->if_flags & IFF_RUNNING)) {
    return;
  }
  for (;;) {
    if ((m = mq_dequeue(&ic->ic_mgtq)) != NULL) {
      ni = m->m_pkthdr.ph_cookie;
      sim_output(r, m, ni);
      continue;
    }
    if ((m = mq_dequeue(&ic->ic_pwrsaveq)) != NULL) {
      ni = m->m_pkthdr.ph_cookie;
      sim_output(r, m, ni);
      continue;
    }
    if (ic->ic_state != IEEE80211_S_RUN) {
      break;
    }
    if ((m = ifq_dequeue(&ifp->if_snd)) == NULL) {
      break;
    }
    ni = NULL;
    if ((m = ieee80211_encap(ifp, m, &ni)) == NULL) {
      continue;
    }
    sim_output(r, m, ni);
  }
}

static void sim_next_scan(void *argument) {
  struct sim_radio *r = argument;
  if (r->ic.ic_state == IEEE80211_S_SCAN) {
    ieee80211_next_scan(&r->ic.ic_if);
  }
}

/*
 * Every beacon interval: an access point sends its beacon; a station that has heard none from its
 * access point for longer than net80211's threshold asks it directly, as iwm does when its
 * firmware reports missed beacons. If that goes unanswered, net80211's watchdog drops to a scan.
 */
static void sim_beacon(void *argument) {
  struct sim_radio *r = argument;
  struct ieee80211com *ic = &r->ic;
  if (ic->ic_state != IEEE80211_S_RUN) {
    return;
  }
  if (r->access_point) {
    struct mbuf *m = ieee80211_beacon_alloc(ic, ic->ic_bss);
    if (m != NULL) {
      sim_send(r, m);
    }
  } else if (nsecuptime() - r->last_beacon >
                 (uint64_t)ic->ic_bmissthres * MSEC_TO_NSEC(SIM_BEACON_MSEC) &&
             ic->ic_mgt_timer == 0) {
    IEEE80211_SEND_MGMT(ic, ic->ic_bss, IEEE80211_FC0_SUBTYPE_PROBE_REQ, 0);
    r->last_beacon = nsecuptime();
  }
  timeout_add_msec(&r->beacon_to, SIM_BEACON_MSEC);
}

/*
 * A joined station's background scan, which net80211 starts when its access point's signal falls
 * below its threshold: listen on each channel in turn, passively, then return to the access point
 * and let net80211 choose whether to move, as iwm's firmware scan does.
 */
static void sim_bgscan_step(void *argument) {
  struct sim_radio *r = argument;
  struct ieee80211com *ic = &r->ic;
  if (r->bgscan_next < 0) {
    return;
  }
  if (ic->ic_state != IEEE80211_S_RUN || !(ic->ic_flags & IEEE80211_F_BGSCAN)) {
    r->bgscan_next = -1;
    return;
  }
  if (r->bgscan_next < (int)nitems(sim_channels)) {
    r->tuned = &ic->ic_channels[sim_channels[r->bgscan_next++]];
    timeout_add_msec(&r->bgscan_to, SIM_DWELL_MSEC);
    return;
  }
  r->bgscan_next = -1;
  r->tuned = ic->ic_bss->ni_chan;
  r->last_beacon = nsecuptime();
  ieee80211_end_scan(&ic->ic_if);
}

static int sim_bgscan_start(struct ieee80211com *ic) {
  struct sim_radio *r = (struct sim_radio *)ic;
  if (r->bgscan_next >= 0) {
    return EBUSY;
  }
  r->bgscan_next = 0;
  timeout_add_msec(&r->bgscan_to, 0);
  return 0;
}

static void sim_bgscan_stop(struct sim_radio *r) {
  r->bgscan_next = -1;
  timeout_del(&r->bgscan_to);
}

static int sim_newstate(struct ieee80211com *ic, enum ieee80211_state nstate, int arg) {
  struct sim_radio *r = (struct sim_radio *)ic;
  timeout_del(&r->scan_to);
  if (nstate != IEEE80211_S_RUN) {
    sim_bgscan_stop(r);
  }
  switch (nstate) {
  case IEEE80211_S_INIT:
    timeout_del(&r->beacon_to);
    break;
  case IEEE80211_S_SCAN:
    /*
     * net80211 counts each scan of every channel as it ends, so a count not seen before is the
     * first channel of the next. One the layer limited passes over the other channels at once,
     * hearing nothing there, as a firmware scan would not visit them.
     */
    if (r->scan_pass != ic->ic_scan_count) {
      r->scan_pass = ic->ic_scan_count;
      r->scan_limited = bsd_wlan_take_scan_limit(&ic->ic_if, r->scan_limit);
    }
    if (r->scan_limited && isclr(r->scan_limit, ieee80211_chan2ieee(ic, ic->ic_bss->ni_chan))) {
      r->tuned = NULL;
      timeout_add_msec(&r->scan_to, 0);
    } else {
      r->tuned = ic->ic_bss->ni_chan;
      timeout_add_msec(&r->scan_to, SIM_DWELL_MSEC);
    }
    break;
  case IEEE80211_S_AUTH:
  case IEEE80211_S_ASSOC:
    r->tuned = ic->ic_bss->ni_chan;
    break;
  case IEEE80211_S_RUN:
    r->tuned = ic->ic_bss->ni_chan;
    r->last_beacon = nsecuptime();
    timeout_add_msec(&r->beacon_to, SIM_BEACON_MSEC);
    break;
  }
  return r->newstate(ic, nstate, arg);
}

static void sim_stop(struct ifnet *ifp) {
  struct sim_radio *r = ifp->if_softc;
  ifp->if_flags &= ~IFF_RUNNING;
  ifp->if_timer = 0;
  ifq_clr_oactive(&ifp->if_snd);
  timeout_del(&r->scan_to);
  timeout_del(&r->beacon_to);
  sim_bgscan_stop(r);
  ieee80211_new_state(&r->ic, IEEE80211_S_INIT, -1);
  r->tuned = NULL;
  r->scan_pass = -1;
}

static void sim_init(struct ifnet *ifp) {
  struct sim_radio *r = ifp->if_softc;
  struct ieee80211com *ic = &r->ic;

  sim_stop(ifp);
  ifp->if_flags |= IFF_RUNNING;
  if (r->access_point) {
    ic->ic_bss->ni_chan = r->home;
    r->tuned = r->home;
    ieee80211_create_ibss(ic, r->home);
  } else {
    ic->ic_bss->ni_chan = ic->ic_ibss_chan;
    ieee80211_new_state(ic, IEEE80211_S_SCAN, -1);
  }
}

static int sim_ioctl(struct ifnet *ifp, u_long command, caddr_t data) {
  int error = 0;
  switch (command) {
  case SIOCSIFADDR:
    ifp->if_flags |= IFF_UP;
    /* FALLTHROUGH */
  case SIOCSIFFLAGS:
    if (ifp->if_flags & IFF_UP) {
      if (((struct sim_radio *)ifp->if_softc)->killed) {
        error = EPERM;
      } else if (!(ifp->if_flags & IFF_RUNNING)) {
        sim_init(ifp);
      }
    } else if (ifp->if_flags & IFF_RUNNING) {
      sim_stop(ifp);
    }
    break;
  default:
    error = ieee80211_ioctl(ifp, command, data);
  }
  if (error == ENETRESET) {
    if ((ifp->if_flags & (IFF_UP | IFF_RUNNING)) == (IFF_UP | IFF_RUNNING)) {
      sim_init(ifp);
    }
    error = 0;
  }
  return error;
}

static struct sim_radio *sim_create(int access_point) {
  int index = -1;
  for (int i = 0; i < SIM_RADIOS; ++i) {
    if (sim_radios[i] == NULL) {
      index = i;
      break;
    }
  }
  if (index < 0) {
    return NULL;
  }
  if (sim_tq == NULL) {
    if ((sim_tq = taskq_create("medium", 1, IPL_NET, 0)) == NULL) {
      return NULL;
    }
    task_set(&sim_medium_task, sim_deliver, NULL);
  }

  struct sim_radio *r = malloc(sizeof(*r), M_DEVBUF, M_WAITOK | M_ZERO);
  struct ieee80211com *ic = &r->ic;
  struct ifnet *ifp = &ic->ic_if;
  r->index = index;
  r->access_point = access_point;

  ic->ic_phytype = IEEE80211_T_OFDM;
  ic->ic_opmode = IEEE80211_M_STA;
  ic->ic_state = IEEE80211_S_INIT;
  ic->ic_caps = IEEE80211_C_WEP | IEEE80211_C_RSN | IEEE80211_C_HOSTAP | IEEE80211_C_SHSLOT |
                IEEE80211_C_SHPREAMBLE | IEEE80211_C_SCANALLBAND | IEEE80211_C_SCANALL;
  ic->ic_max_rssi = 0; /* signals are in dBm */
  ic->ic_sup_rates[IEEE80211_MODE_11A] = ieee80211_std_rateset_11a;
  ic->ic_sup_rates[IEEE80211_MODE_11B] = ieee80211_std_rateset_11b;
  ic->ic_sup_rates[IEEE80211_MODE_11G] = ieee80211_std_rateset_11g;
  for (size_t i = 0; i < nitems(sim_channels); ++i) {
    struct ieee80211_channel *c = &ic->ic_channels[sim_channels[i]];
    if (sim_channels[i] < 36) {
      c->ic_freq = ieee80211_ieee2mhz(sim_channels[i], IEEE80211_CHAN_2GHZ);
      c->ic_flags =
          IEEE80211_CHAN_CCK | IEEE80211_CHAN_OFDM | IEEE80211_CHAN_DYN | IEEE80211_CHAN_2GHZ;
    } else {
      c->ic_freq = ieee80211_ieee2mhz(sim_channels[i], IEEE80211_CHAN_5GHZ);
      c->ic_flags = IEEE80211_CHAN_A;
    }
  }

  ic->ic_myaddr[0] = 0x02;
  ic->ic_myaddr[4] = access_point ? 2 : 1;
  ic->ic_myaddr[5] = access_point ? (uint8_t)index : 0;

  ifp->if_softc = r;
  ifp->if_flags = IFF_BROADCAST | IFF_SIMPLEX | IFF_MULTICAST;
  ifp->if_ioctl = sim_ioctl;
  ifp->if_start = sim_start;
  ifp->if_watchdog = ieee80211_watchdog;
  snprintf(ifp->if_xname, sizeof(ifp->if_xname), "sim%d", index);

  timeout_set(&r->scan_to, sim_next_scan, r);
  timeout_set(&r->beacon_to, sim_beacon, r);
  timeout_set(&r->bgscan_to, sim_bgscan_step, r);
  r->bgscan_next = -1;
  r->scan_pass = -1;

  if_attach(ifp);
  ieee80211_ifattach(ifp);
  r->newstate = ic->ic_newstate;
  ic->ic_newstate = sim_newstate;
  ieee80211_media_init(ifp, ieee80211_media_change, ieee80211_media_status);
  if (access_point) {
    ic->ic_opmode = IEEE80211_M_HOSTAP;
  } else {
    ic->ic_bgscan_start = sim_bgscan_start;
  }

  for (int i = 0; i < SIM_RADIOS; ++i) {
    int16_t signal = i == index ? 0 : SIM_SIGNAL_DEFAULT;
    sim_signals[index][i] = signal;
    sim_signals[i][index] = signal;
  }
  sim_radios[index] = r;
  return r;
}

struct ifnet *sim_station(void) {
  if (sim_the_station == NULL) {
    struct sim_radio *r = sim_create(0);
    if (r != NULL) {
      sim_the_station = &r->ic.ic_if;
    }
  }
  return sim_the_station;
}

struct ifnet *sim_access_point_start(const uint8_t *ssid, size_t ssid_length, uint16_t channel,
                                     const uint8_t *pmk, int hidden,
                                     void (*deliver)(void *, struct mbuf *), void *argument) {
  int known = 0;
  for (size_t i = 0; i < nitems(sim_channels); ++i) {
    known |= sim_channels[i] == channel;
  }
  if (!known || ssid_length == 0) {
    return NULL;
  }

  struct sim_radio *r = sim_create(1);
  if (r == NULL) {
    return NULL;
  }
  struct ifnet *ifp = &r->ic.ic_if;
  r->home = &r->ic.ic_channels[channel];
  ifp->if_deliver = deliver;
  ifp->if_deliver_arg = argument;
  if (hidden) {
    r->ic.ic_userflags |= IEEE80211_F_HIDENWID;
  }

  struct ifreq ifr;
  memset(&ifr, 0, sizeof(ifr));
  if (bsd_wlan_configure(ifp, ssid, ssid_length, pmk) != 0) {
    sim_access_point_stop(ifp);
    return NULL;
  }
  ifp->if_flags |= IFF_UP;
  ifr.ifr_flags = ifp->if_flags;
  sim_ioctl(ifp, SIOCSIFFLAGS, (caddr_t)&ifr);
  return ifp;
}

void sim_access_point_stop(struct ifnet *ifp) {
  struct sim_radio *r = ifp->if_softc;
  ifp->if_flags &= ~IFF_UP;
  sim_stop(ifp);
  sim_radios[r->index] = NULL;
  timeout_del_barrier(&r->scan_to);
  timeout_del_barrier(&r->beacon_to);
  timeout_del_barrier(&r->bgscan_to);
  ieee80211_ifdetach(ifp);
  if_detach(ifp);
  free(r, M_DEVBUF, sizeof(*r));
}

void sim_set_signal(struct ifnet *one, struct ifnet *other, int16_t signal) {
  struct sim_radio *a = one->if_softc;
  struct sim_radio *b = other->if_softc;
  sim_signals[a->index][b->index] = signal;
  sim_signals[b->index][a->index] = signal;
}

void sim_set_killed(struct ifnet *ifp, int killed) {
  struct sim_radio *r = ifp->if_softc;
  r->killed = killed != 0;
  bsd_wlan_set_killed(ifp, r->killed);
  if (r->killed && (ifp->if_flags & IFF_RUNNING)) {
    sim_stop(ifp);
  } else if (!r->killed && (ifp->if_flags & (IFF_UP | IFF_RUNNING)) == IFF_UP) {
    sim_init(ifp);
  }
}

void sim_rekey(struct ifnet *ifp) {
  struct ieee80211com *ic = (struct ieee80211com *)ifp;
  if (ic->ic_opmode == IEEE80211_M_HOSTAP && ic->ic_state == IEEE80211_S_RUN &&
      (ic->ic_flags & IEEE80211_F_RSNON)) {
    ieee80211_setkeys(ic);
  }
}

int sim_end_scan(struct ifnet *ifp) {
  struct sim_radio *r = ifp->if_softc;
  int s = splnet();
  if (r->ic.ic_state == IEEE80211_S_SCAN && timeout_pending(&r->scan_to)) {
    timeout_del(&r->scan_to);
    ieee80211_end_scan(ifp);
  }
  splx(s);
  return 0;
}

void sim_address(struct ifnet *ifp, uint8_t address[6]) {
  memcpy(address, ((struct ieee80211com *)ifp)->ic_myaddr, IEEE80211_ADDR_LEN);
}
