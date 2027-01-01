/*
 * A radio's control half for the program: scanning, joining, leaving and status, through the
 * ioctls ifconfig uses, plus what net80211 does not record: why an access point ended an
 * association, and why joining failed. See bsd/wlan.h and drivers/wireless.md.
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
#include <net80211/ieee80211_ioctl.h>
#include <net80211/ieee80211_ra.h>
#include <net80211/ieee80211_ra_vht.h>

#include "bsd.h"
#include "wlan.h"

/* How many scans with nothing matching, after a join was asked for, report the network missing. */
#define WLAN_NOT_FOUND_SCANS 2

/*
 * How many handshake timeouts in a row, within one join, mean the key is wrong. One can be left
 * over from an earlier attempt: an access point's handshake timer outlives the station leaving.
 */
#define WLAN_WRONG_KEY_TIMEOUTS 2

/* How long a scan may take before what was heard so far is reported. */
#define WLAN_SCAN_LIMIT SEC_TO_NSEC(10)

/*
 * How long a background scan, and the move to another access point it may end in, may take before
 * it counts as stuck; and how long once the access point has ended the association meanwhile.
 */
#define WLAN_BGSCAN_LIMIT_SEC 10
#define WLAN_BGSCAN_ENDED_LIMIT_SEC 1

/*
 * How many of the program's frames a joined radio's send queue takes before bsd_wlan_has_room says
 * it is full. A quarter of the queue: the hardware's ring holds most of what is waiting, and the
 * rest of the queue is room for net80211's own frames.
 */
#define WLAN_SEND_LIMIT (IFQ_MAXLEN / 4)

/* How long a radio leaving a network gives its deauthentication to reach the air. */
#define WLAN_LEAVE_MSEC 20

/*
 * How long a radio brought up only to scan stays up afterwards, scanning on, before it goes down.
 * A join within that time starts from the running radio and what it has heard (see bsd_wlan_join),
 * where bringing it up again would load the firmware and scan every channel first.
 */
#define WLAN_LINGER_SEC 30

/* Not in net80211's headers; releases what a pending switch of access points holds. */
void ieee80211_node_free_unref_cb(struct ieee80211_node *);

struct wlan {
  struct ifnet *ifp;
  struct bsd_wlan_hooks hooks;
  int (*newstate)(struct ieee80211com *, enum ieee80211_state, int);
  int (*output)(struct ifnet *, struct mbuf *, struct sockaddr *, struct rtentry *);

  /* A join was asked for and has not been given up. */
  int wanted;

  /* The driver's hardware switch holds the radio off; see bsd_wlan_set_killed. */
  int killed;
  uint8_t failure;
  uint16_t reason;

  /* ic_scan_count when the join began, to count the scans that found nothing. */
  uint8_t join_scans;

  /*
   * A failure that ends the join, decided on an input thread and acted on by the control thread.
   * net80211 tries again meanwhile, so it is kept apart from `failure`, which a success clears.
   */
  int giving_up;
  uint8_t give_up_failure;
  uint16_t give_up_reason;

  /* Handshake timeouts since the join began or the handshake last completed. */
  int handshake_timeouts;

  /* See bsd_wlan_count_aggregate. */
  uint64_t aggregated;
  uint64_t acknowledged;
  uint64_t aggregates;

  /* See bsd_wlan_count_finished. */
  uint64_t finished;
  uint64_t nanoseconds;
  uint64_t longest_nanoseconds;

  /* See bsd_wlan_set_he_rate. */
  int he_mcs;
  int he_streams;
  int he_width;
  int he_guard;

  /* See bsd_wlan_set_rate; zero until a driver says one. */
  uint64_t told_rate;
  int told_width;

  /* See bsd_wlan_set_measures. */
  int measures;

  /* For a driver that normalizes signal levels: what its zero is in dBm. */
  int has_signal_floor;
  int16_t signal_floor;

  /* The driver's background scan, wrapped to watch for one that never ends; see wlan_bgscan_stuck.
   */
  int (*bgscan_start)(struct ieee80211com *);
  struct timeout bgscan_watch;

  /*
   * The radio is up only because a scan brought it up, and goes down when `linger` fires unless a
   * join or another scan comes first. Changed on the control thread only.
   */
  int lingering;
  struct timeout linger;
  struct task linger_task;

  /* The driver's way to end the scan it is running at once; see bsd_wlan_set_end_scan. */
  int (*end_scan)(struct ifnet *);

  /*
   * A scan limited to `limit`'s channels: asked for (`limit_wanted`) until the driver starts the
   * scan it limits and takes it (`limit_taken`), when net80211's scan count was `limit_count`.
   * Only for a driver that limits scans (`limits_scans`). Changed under the kernel lock.
   */
  int limits_scans;
  int limit_wanted;
  int limit_taken;
  uint8_t limit_count;
  uint8_t limit[BSD_WLAN_CHANNEL_BYTES];
};

static struct wlan wlans[4];
static struct taskq *wlan_tq;

static struct wlan *wlan_of(struct ifnet *ifp) {
  for (size_t i = 0; i < nitems(wlans); ++i) {
    if (wlans[i].ifp == ifp) {
      return &wlans[i];
    }
  }
  return NULL;
}

static void wlan_changed(void *argument) {
  struct wlan *w = argument;
  w->hooks.changed(w->hooks.argument);
}

static void wlan_fail(struct wlan *w, uint8_t failure, uint16_t reason) {
  w->failure = failure;
  w->reason = reason;
}

static int16_t wlan_signal(const struct wlan *w, const struct ieee80211com *ic,
                           const struct ieee80211_node *ni);

/*
 * A join's steps, and any fall back from them, which net80211 prints only for an interface marked
 * IFF_DEBUG. Scanning on its own, which repeats while nothing is found, is not logged.
 */
static void wlan_log_progress(struct wlan *w, enum ieee80211_state ostate,
                              enum ieee80211_state nstate) {
  struct ieee80211com *ic = (struct ieee80211com *)w->ifp;
  struct ieee80211_node *ni = ic->ic_bss;
  if (ostate == nstate || (ostate < IEEE80211_S_AUTH && nstate < IEEE80211_S_AUTH)) {
    return;
  }
  if (nstate == IEEE80211_S_AUTH && ni != NULL && ni->ni_chan != NULL &&
      ni->ni_chan != IEEE80211_CHAN_ANYC) {
    printf("%s: authenticating with %s on channel %u%s, signal %d dBm\n", w->ifp->if_xname,
           ether_sprintf(ni->ni_bssid), ieee80211_chan2ieee(ic, ni->ni_chan),
           (ni->ni_chan->ic_flags & IEEE80211_CHAN_PASSIVE) ? " (passive)" : "",
           wlan_signal(w, ic, ni));
    return;
  }
  printf("%s: %s -> %s\n", w->ifp->if_xname, ieee80211_state_name[ostate],
         ieee80211_state_name[nstate]);
}

/*
 * Every state change passes through here before the driver's handler, so a fall out of RUN or out
 * of authentication that no frame explained can be named.
 */
static int wlan_newstate(struct ieee80211com *ic, enum ieee80211_state nstate, int arg) {
  struct wlan *w = wlan_of(&ic->ic_if);
  enum ieee80211_state ostate = ic->ic_state;

  /* A radio its switch turned off has not lost its network, only stopped looking for it. */
  if (w->wanted && !w->killed && ic->ic_opmode == IEEE80211_M_STA &&
      w->failure == BSD_WLAN_FAILURE_NONE) {
    /*
     * Leaving RUN for AUTH with no frame to explain it is a roam: a background scan chose another
     * access point of the same network.
     */
    if (ostate == IEEE80211_S_RUN && nstate < IEEE80211_S_RUN && nstate != IEEE80211_S_AUTH) {
      wlan_fail(w, BSD_WLAN_FAILURE_LOST, 0);
    } else if ((ostate == IEEE80211_S_AUTH || ostate == IEEE80211_S_ASSOC) &&
               nstate == IEEE80211_S_SCAN) {
      wlan_fail(w, BSD_WLAN_FAILURE_NO_ANSWER, 0);
    }
  }
  if (nstate == IEEE80211_S_RUN && !w->giving_up) {
    wlan_fail(w, BSD_WLAN_FAILURE_NONE, 0);
  }
  if (ic->ic_bss != NULL && ic->ic_bss->ni_port_valid) {
    w->handshake_timeouts = 0;
  }
  wlan_log_progress(w, ostate, nstate);

  int error = w->newstate(ic, nstate, arg);
  wlan_changed(w);
  return error;
}

/*
 * Drops the program's frames until the handshake has set the keys, since they would be sent in the
 * clear. net80211 does this for the cards it makes the 802.11 frames for, but not for one whose
 * firmware makes them, as bwfm's does. The handshake's own frames do not come this way.
 */
static int wlan_output(struct ifnet *ifp, struct mbuf *m, struct sockaddr *address,
                       struct rtentry *route) {
  struct ieee80211com *ic = (struct ieee80211com *)ifp;
  if ((ic->ic_flags & IEEE80211_F_RSNON) && !ic->ic_bss->ni_port_valid) {
    m_freem(m);
    return ENETDOWN;
  }
  return wlan_of(ifp)->output(ifp, m, address, route);
}

static int wlan_ioctl(struct ifnet *ifp, u_long command, void *data) {
  return ifp->if_ioctl(ifp, command, (caddr_t)data);
}

/*
 * The same request made of net80211 alone, bypassing the driver, which answers the ENETRESET a
 * changed network name or key returns by stopping the radio and starting it again: for iwm and
 * iwlmld, loading the firmware. A radio that is scanning needs none of that, since net80211 matches
 * what it has heard against the new settings as each scan ends.
 */
static int wlan_ioctl_running(struct ifnet *ifp, u_long command, void *data) {
  int error = ieee80211_ioctl(ifp, command, (caddr_t)data);
  return error == ENETRESET ? 0 : error;
}

typedef int (*wlan_ioctl_fn)(struct ifnet *, u_long, void *);

static int wlan_set_up(struct ifnet *ifp, int up) {
  struct ifreq ifr;
  memset(&ifr, 0, sizeof(ifr));
  if (up) {
    ifp->if_flags |= IFF_UP;
  } else {
    ifp->if_flags &= ~IFF_UP;
  }
  ifr.ifr_flags = ifp->if_flags;
  return wlan_ioctl(ifp, SIOCSIFFLAGS, &ifr);
}

/*
 * Takes the radio down, first telling the access point it is joined to that it is leaving: iwm and
 * the simulator leave RUN without a frame when they stop, which leaves the access point holding the
 * association until its own timer ends it. The driver transmits from if_start, so the frame is with
 * the hardware once it is sent; the wait gives the hardware time to put it on the air before it
 * stops.
 */
static int wlan_set_down(struct ifnet *ifp) {
  struct ieee80211com *ic = (struct ieee80211com *)ifp;
  if (!(ifp->if_flags & IFF_UP)) {
    return 0;
  }
  if (ic->ic_opmode == IEEE80211_M_STA && ic->ic_state == IEEE80211_S_RUN && ic->ic_bss != NULL) {
    IEEE80211_SEND_MGMT(ic, ic->ic_bss, IEEE80211_FC0_SUBTYPE_DEAUTH, IEEE80211_REASON_AUTH_LEAVE);
    tsleep_nsec(&ic->ic_bss, PWAIT, "wlanleave", MSEC_TO_NSEC(WLAN_LEAVE_MSEC));
  }
  return wlan_set_up(ifp, 0);
}

static int wlan_set_nwid_with(wlan_ioctl_fn ioctl, struct ifnet *ifp, const uint8_t *ssid,
                              size_t length) {
  struct ieee80211_nwid nwid;
  struct ifreq ifr;
  memset(&nwid, 0, sizeof(nwid));
  memcpy(nwid.i_nwid, ssid, length);
  nwid.i_len = (uint8_t)length;
  memset(&ifr, 0, sizeof(ifr));
  ifr.ifr_data = (caddr_t)&nwid;
  int error = ioctl(ifp, SIOCS80211NWID, &ifr);
  return error == ENETRESET ? 0 : error;
}

static int wlan_set_nwid(struct ifnet *ifp, const uint8_t *ssid, size_t length) {
  return wlan_set_nwid_with(wlan_ioctl, ifp, ssid, length);
}

/* Sets WPA2-PSK with the given PMK, or turns WPA off when `pmk` is null. */
static int wlan_set_wpa_with(wlan_ioctl_fn ioctl, struct ifnet *ifp, const uint8_t *pmk) {
  struct ieee80211_wpapsk psk;
  struct ieee80211_wpaparams parameters;
  int error;

  memset(&psk, 0, sizeof(psk));
  strlcpy(psk.i_name, ifp->if_xname, sizeof(psk.i_name));
  memset(&parameters, 0, sizeof(parameters));
  strlcpy(parameters.i_name, ifp->if_xname, sizeof(parameters.i_name));

  if (pmk != NULL) {
    psk.i_enabled = 1;
    memcpy(psk.i_psk, pmk, sizeof(psk.i_psk));
    parameters.i_enabled = 1;
    parameters.i_protos = IEEE80211_WPA_PROTO_WPA2;
    parameters.i_akms = IEEE80211_WPA_AKM_PSK;
    parameters.i_ciphers = IEEE80211_WPA_CIPHER_CCMP;
    parameters.i_groupcipher = IEEE80211_WPA_CIPHER_CCMP;
  }

  /* The key first, since enabling WPA with PSK checks that one is set. */
  error = ioctl(ifp, SIOCS80211WPAPSK, &psk);
  if (error == 0 || error == ENETRESET) {
    error = ioctl(ifp, SIOCS80211WPAPARMS, &parameters);
  }
  explicit_bzero(&psk, sizeof(psk));
  return error == ENETRESET ? 0 : error;
}

static int wlan_set_wpa(struct ifnet *ifp, const uint8_t *pmk) {
  return wlan_set_wpa_with(wlan_ioctl, ifp, pmk);
}

static int wlan_set_bssid_with(wlan_ioctl_fn ioctl, struct ifnet *ifp, const uint8_t *bssid) {
  struct ieee80211_bssid request;
  memset(&request, 0, sizeof(request));
  strlcpy(request.i_name, ifp->if_xname, sizeof(request.i_name));
  if (bssid != NULL) {
    memcpy(request.i_bssid, bssid, IEEE80211_ADDR_LEN);
  }
  int error = ioctl(ifp, SIOCS80211BSSID, &request);
  return error == ENETRESET ? 0 : error;
}

static int wlan_set_bssid(struct ifnet *ifp, const uint8_t *bssid) {
  return wlan_set_bssid_with(wlan_ioctl, ifp, bssid);
}

/* Takes down a radio a scan left up, unless something since has kept it. On the control thread. */
static void wlan_linger_end(void *argument) {
  struct wlan *w = argument;
  if (w->lingering && !w->wanted) {
    w->lingering = 0;
    wlan_set_down(w->ifp);
  }
}

static void wlan_linger_expired(void *argument) {
  struct wlan *w = argument;
  task_add(wlan_tq, &w->linger_task);
}

/* Keeps a radio up for WLAN_LINGER_SEC more, or stops doing so. */
static void wlan_linger(struct wlan *w, int keep) {
  w->lingering = keep;
  if (keep) {
    timeout_add_sec(&w->linger, WLAN_LINGER_SEC);
  } else {
    timeout_del(&w->linger);
  }
}

static void wlan_channel(struct ieee80211com *ic, const struct ieee80211_channel *c,
                         struct bsd_wlan_channel *out) {
  out->number = (uint16_t)ieee80211_chan2ieee(ic, c);
  out->frequency = c->ic_freq;
  out->band = IEEE80211_IS_CHAN_5GHZ(c) ? 1 : 0;
  out->passive = (c->ic_flags & IEEE80211_CHAN_PASSIVE) != 0;
}

/* What a node's beacons offered, judged by the strongest key management it named. */
static uint8_t wlan_security(const struct ieee80211_node *ni) {
  if (!(ni->ni_capinfo & IEEE80211_CAPINFO_PRIVACY)) {
    return BSD_WLAN_OPEN;
  }
  if (ni->ni_rsnprotos == 0) {
    return BSD_WLAN_WEP;
  }
  unsigned int akms = ni->ni_supported_rsnakms;
  if (akms & (IEEE80211_AKM_PSK | IEEE80211_AKM_SHA256_PSK)) {
    return BSD_WLAN_WPA2_PERSONAL;
  }
  if (akms & IEEE80211_AKM_SAE) {
    return BSD_WLAN_WPA3_PERSONAL;
  }
  return BSD_WLAN_ENTERPRISE;
}

static uint64_t wlan_rate(const struct ieee80211_rateset *rates, int index) {
  if (rates->rs_nrates == 0) {
    return 0;
  }
  if (index < 0 || index >= rates->rs_nrates) {
    index = rates->rs_nrates - 1;
  }
  return (uint64_t)(rates->rs_rates[index] & IEEE80211_RATE_VAL) * 500000;
}

/*
 * A signal in dBm. net80211 keeps it in a byte, which drivers fill with dBm when ic_max_rssi is 0,
 * and otherwise with a level up from a floor only the driver knows (bsd_wlan_set_signal_floor).
 */
static int16_t wlan_signal(const struct wlan *w, const struct ieee80211com *ic,
                           const struct ieee80211_node *ni) {
  if (ic->ic_max_rssi == 0) {
    return (int8_t)ni->ni_rssi;
  }
  return w != NULL && w->has_signal_floor ? (int16_t)(w->signal_floor + ni->ni_rssi) : 0;
}

void bsd_wlan_set_killed(struct ifnet *ifp, int killed) {
  struct wlan *w = wlan_of(ifp);
  if (w != NULL && w->killed != (killed != 0)) {
    w->killed = killed != 0;
    wlan_changed(w);
  }
}

void bsd_wlan_set_signal_floor(struct ifnet *ifp, int16_t floor) {
  struct wlan *w = wlan_of(ifp);
  if (w != NULL) {
    w->has_signal_floor = 1;
    w->signal_floor = floor;
  }
}

/* A symbol's data subcarriers carry this much every 12.8 us and the guard interval. */
uint64_t bsd_wlan_he_rate(int mcs, int streams, int width, int guard) {
  /* Data bits each subcarrier carries, in twelfths: MCS 11's are 10 bits at a 5/6 code rate. */
  static const uint8_t twelfths[] = {6, 12, 18, 24, 36, 48, 54, 60, 72, 80, 90, 100};
  static const struct {
    int width;
    int subcarriers;
  } widths[] = {{20, 234}, {40, 468}, {80, 980}, {160, 1960}};

  if (mcs < 0 || mcs >= (int)nitems(twelfths) || streams < 1 || guard < 0) {
    return 0;
  }
  for (size_t i = 0; i < nitems(widths); ++i) {
    if (widths[i].width == width) {
      return (uint64_t)widths[i].subcarriers * twelfths[mcs] * streams * 10000000 /
             (12 * (128 + (uint64_t)guard));
    }
  }
  return 0;
}

void bsd_wlan_set_he_rate(struct ifnet *ifp, int mcs, int streams, int width, int guard) {
  struct wlan *w = wlan_of(ifp);
  if (w != NULL) {
    w->he_mcs = mcs;
    w->he_streams = streams;
    w->he_width = width;
    w->he_guard = guard;
  }
}

void bsd_wlan_set_rate(struct ifnet *ifp, uint64_t bits_per_second, int width) {
  struct wlan *w = wlan_of(ifp);
  if (w != NULL) {
    w->told_rate = bits_per_second;
    w->told_width = width;
  }
}

/* Whether two rates are within `slack` of each other. */
static int wlan_near(uint64_t a, uint64_t b, uint64_t slack) {
  return (a > b ? a - b : b - a) <= slack;
}

/*
 * The newest standard that has the rate a driver said at the width it said. Which of its
 * modulations and how many streams make that rate is left unsaid, since several do. net80211's
 * tables round to half a megabit.
 */
static uint8_t wlan_told_standard(const struct wlan *w) {
  static const int guards[] = {8, 16, 32};
  int chan40 = w->told_width == 40, chan80 = w->told_width == 80;
  uint64_t told = w->told_rate;

  for (int i = 0; i < 12 * 4 * (int)nitems(guards); ++i) {
    uint64_t rate = bsd_wlan_he_rate(i % 12, i / 12 % 4 + 1, w->told_width, guards[i / 48]);
    if (rate != 0 && wlan_near(told, rate, rate / 1000)) {
      return BSD_WLAN_HE;
    }
  }
  for (int i = 0; i < IEEE80211_VHT_NUM_RATESETS; ++i) {
    const struct ieee80211_vht_rateset *rs = &ieee80211_std_ratesets_11ac[i];
    for (uint32_t at = 0; rs->chan40 == chan40 && rs->chan80 == chan80 && at < rs->nrates; ++at) {
      if (wlan_near(told, (uint64_t)rs->rates[at] * 500000, 500000)) {
        return BSD_WLAN_VHT;
      }
    }
  }
  for (int i = 0; i < IEEE80211_HT_NUM_RATESETS; ++i) {
    const struct ieee80211_ht_rateset *rs = &ieee80211_std_ratesets_11n[i];
    for (uint32_t at = 0; rs->chan40 == chan40 && !chan80 && at < rs->nrates; ++at) {
      if (wlan_near(told, (uint64_t)rs->rates[at] * 500000, 500000)) {
        return BSD_WLAN_HT;
      }
    }
  }
  return BSD_WLAN_LEGACY;
}

/*
 * The rate rate selection chose for the access point. A driver says its 802.11ax rates itself;
 * others are in net80211's tables, with the width and guard interval a driver sends them at: VHT at
 * 80 MHz where the channel and the access point allow it, then 40, then 20, as iwm programs its
 * firmware. A rate a table lacks reads as zero rather than reaching net80211's lookups, which
 * panic.
 */
static void wlan_rate_of(const struct wlan *w, struct ieee80211_node *ni,
                         struct bsd_wlan_status *status) {
  int chan40 = ieee80211_node_supports_ht_chan40(ni);
  if (w->told_rate != 0) {
    status->standard = wlan_told_standard(w);
    status->width = (uint16_t)w->told_width;
    status->bits_per_second = w->told_rate;
  } else if (ni->ni_flags & IEEE80211_NODE_HE) {
    status->standard = BSD_WLAN_HE;
    status->mcs = (uint8_t)w->he_mcs;
    status->streams = (uint8_t)w->he_streams;
    status->width = (uint16_t)w->he_width;
    status->short_guard = w->he_guard == 8;
    status->bits_per_second = bsd_wlan_he_rate(w->he_mcs, w->he_streams, w->he_width, w->he_guard);
  } else if (ni->ni_flags & IEEE80211_NODE_VHT) {
    int chan80 =
        (ni->ni_chan->ic_xflags & IEEE80211_CHANX_80MHZ) && ieee80211_node_supports_vht_chan80(ni);
    int sgi = ieee80211_ra_vht_use_sgi(ni);
    status->standard = BSD_WLAN_VHT;
    status->mcs = (uint8_t)ni->ni_txmcs;
    status->streams = (uint8_t)ni->ni_vht_ss;
    status->width = chan80 ? 80 : (chan40 ? 40 : 20);
    status->short_guard = (uint8_t)sgi;
    status->bits_per_second = 0;
    for (int i = 0; i < IEEE80211_VHT_NUM_RATESETS; ++i) {
      const struct ieee80211_vht_rateset *rs = &ieee80211_std_ratesets_11ac[i];
      if (rs->num_ss == ni->ni_vht_ss && rs->chan80 == chan80 &&
          rs->chan40 == (chan80 ? 0 : chan40) && rs->sgi == sgi && ni->ni_txmcs >= 0 &&
          (uint32_t)ni->ni_txmcs < rs->nrates) {
        status->bits_per_second = (uint64_t)rs->rates[ni->ni_txmcs] * 500000;
        break;
      }
    }
  } else if (ni->ni_flags & IEEE80211_NODE_HT) {
    int sgi = ieee80211_ra_use_ht_sgi(ni);
    status->standard = BSD_WLAN_HT;
    status->mcs = (uint8_t)ni->ni_txmcs;
    status->streams = (uint8_t)(ni->ni_txmcs / 8 + 1);
    status->width = chan40 ? 40 : 20;
    status->short_guard = (uint8_t)sgi;
    status->bits_per_second = 0;
    for (int i = 0; i < IEEE80211_HT_NUM_RATESETS; ++i) {
      const struct ieee80211_ht_rateset *rs = &ieee80211_std_ratesets_11n[i];
      if (rs->chan40 == chan40 && rs->sgi == sgi && ni->ni_txmcs >= rs->min_mcs &&
          ni->ni_txmcs <= rs->max_mcs) {
        status->bits_per_second = (uint64_t)rs->rates[ni->ni_txmcs - rs->min_mcs] * 500000;
        break;
      }
    }
  } else {
    status->standard = BSD_WLAN_LEGACY;
    status->width = 20;
    status->bits_per_second = wlan_rate(&ni->ni_rates, ni->ni_txrate);
  }

  for (int tid = 0; tid < IEEE80211_NUM_TID; ++tid) {
    status->transmit_aggregation += ni->ni_tx_ba[tid].ba_state == IEEE80211_BA_AGREED;
    status->receive_aggregation += ni->ni_rx_ba[tid].ba_state == IEEE80211_BA_AGREED;
  }
}

void bsd_wlan_read_received(struct ifnet *ifp, struct bsd_wlan_received *received) {
  struct ieee80211com *ic = (struct ieee80211com *)ifp;
  const struct ieee80211_stats *stats = &ic->ic_stats;

  memset(received, 0, sizeof(*received));
  received->frames = ifp->if_ipackets;
  received->undecryptable = stats->is_ccmp_dec_errs + stats->is_tkip_icv_errs +
                            stats->is_rx_wepfail + stats->is_rx_locmicfail;
  received->replayed = stats->is_ccmp_replays + stats->is_tkip_replays;
  received->unprotected = stats->is_rx_unencrypted + stats->is_rx_nowep;
  received->unauthorized = stats->is_rx_unauth;
  received->key_messages = stats->is_rx_eapol_key;
  received->key_refused = stats->is_rx_eapol_replay + stats->is_rx_eapol_badmic;
  received->errors = ifp->if_ierrors;
  received->duplicates = stats->is_rx_dup;
  received->late = stats->is_ht_rx_frame_below_ba_winstart;
}

void bsd_wlan_read_sent(struct ifnet *ifp, struct bsd_wlan_sent *sent) {
  const struct wlan *w = wlan_of(ifp);

  memset(sent, 0, sizeof(*sent));
  sent->frames = ifp->if_snd.ifq_packets;
  sent->dropped = ifp->if_snd.ifq_qdrops;
  /* if_enqueue counts a drop as an error too. */
  sent->errors = ifp->if_oerrors - ifp->if_snd.ifq_qdrops;
  if (w != NULL) {
    sent->aggregated = w->aggregated;
    sent->acknowledged = w->acknowledged;
    sent->aggregates = w->aggregates;
    sent->finished = w->finished;
    sent->nanoseconds = w->nanoseconds;
    sent->longest_nanoseconds = w->longest_nanoseconds;
  }
}

void bsd_wlan_count_aggregate(struct ifnet *ifp, unsigned int sent, unsigned int acknowledged) {
  struct wlan *w = wlan_of(ifp);
  if (w != NULL) {
    w->aggregated += sent;
    w->acknowledged += acknowledged;
    ++w->aggregates;
  }
}

void bsd_wlan_count_finished(struct ifnet *ifp, uint64_t nanoseconds) {
  struct wlan *w = wlan_of(ifp);
  if (w != NULL) {
    ++w->finished;
    w->nanoseconds += nanoseconds;
    w->longest_nanoseconds = MAX(w->longest_nanoseconds, nanoseconds);
  }
}

int bsd_wlan_has_room(struct ifnet *ifp) {
  const struct ieee80211com *ic = (const struct ieee80211com *)ifp;
  KERNEL_ASSERT_LOCKED();
  if (ic->ic_state != IEEE80211_S_RUN || ifq_len(&ifp->if_snd) < WLAN_SEND_LIMIT) {
    return 1;
  }
  ifp->if_snd.ifq_room_below = WLAN_SEND_LIMIT / 2;
  ifp->if_snd.ifq_room_wanted = 1;
  return 0;
}

int bsd_wlan_status_changed(const struct bsd_wlan_status *before,
                            const struct bsd_wlan_status *after) {
  struct bsd_wlan_status a = *before, b = *after;
  a.signal = b.signal = 0;
  a.bits_per_second = b.bits_per_second = 0;
  a.standard = b.standard = 0;
  a.mcs = b.mcs = 0;
  a.streams = b.streams = 0;
  a.width = b.width = 0;
  a.short_guard = b.short_guard = 0;
  a.transmit_aggregation = b.transmit_aggregation = 0;
  a.receive_aggregation = b.receive_aggregation = 0;
  return memcmp(&a, &b, sizeof(a)) != 0;
}

/*
 * While net80211 runs a background scan it ignores an access point ending the association, and once
 * the scan has chosen another access point it sends only management frames until the driver has
 * flushed what it queued for the old one. A scan or a switch that never finishes leaves the station
 * joined in name, sending nothing, deaf to the access point telling it so. Scan again instead.
 */
static void wlan_bgscan_stuck(void *argument) {
  struct wlan *w = argument;
  struct ieee80211com *ic = (struct ieee80211com *)w->ifp;
  int s = splnet();
  if ((ic->ic_flags & IEEE80211_F_BGSCAN) && ic->ic_state == IEEE80211_S_RUN) {
    printf("%s: background scan did not finish; scanning again\n", w->ifp->if_xname);
    ic->ic_xflags &= ~IEEE80211_F_TX_MGMT_ONLY;
    if (ic->ic_bss != NULL) {
      ieee80211_node_free_unref_cb(ic->ic_bss);
    }
    ic->ic_flags &= ~IEEE80211_F_BGSCAN;
    ieee80211_new_state(ic, IEEE80211_S_SCAN, -1);
  }
  splx(s);
}

static int wlan_bgscan_start(struct ieee80211com *ic) {
  struct wlan *w = wlan_of(&ic->ic_if);
  int error = w->bgscan_start(ic);
  if (error == 0) {
    timeout_add_sec(&w->bgscan_watch, WLAN_BGSCAN_LIMIT_SEC);
  }
  return error;
}

int bsd_wlan_attach(struct ifnet *ifp, const struct bsd_wlan_hooks *hooks) {
  struct ieee80211com *ic = (struct ieee80211com *)ifp;
  struct wlan *w = wlan_of(NULL);
  if (w == NULL) {
    return ENOMEM;
  }
  if (wlan_tq == NULL) {
    wlan_tq = taskq_create("wlanctl", 1, IPL_NET, 0);
    if (wlan_tq == NULL) {
      return ENOMEM;
    }
  }

  memset(w, 0, sizeof(*w));
  w->ifp = ifp;
  w->hooks = *hooks;
  w->newstate = ic->ic_newstate;
  ic->ic_newstate = wlan_newstate;
  w->output = ifp->if_output;
  ifp->if_output = wlan_output;
  ifp->if_deliver = hooks->deliver;
  ifp->if_deliver_arg = hooks->argument;
  ifp->if_link_hook = wlan_changed;
  ifp->if_link_hook_arg = w;
  ifp->if_room = hooks->room;
  ifp->if_room_arg = hooks->argument;
  timeout_set(&w->bgscan_watch, wlan_bgscan_stuck, w);
  timeout_set(&w->linger, wlan_linger_expired, w);
  task_set(&w->linger_task, wlan_linger_end, w);
  if (ic->ic_bgscan_start != NULL) {
    w->bgscan_start = ic->ic_bgscan_start;
    ic->ic_bgscan_start = wlan_bgscan_start;
  }
  return 0;
}

void bsd_wlan_set_limited_scans(struct ifnet *ifp) {
  struct wlan *w = wlan_of(ifp);
  if (w != NULL) {
    w->limits_scans = 1;
  }
}

int bsd_wlan_take_scan_limit(struct ifnet *ifp, uint8_t *channels) {
  struct ieee80211com *ic = (struct ieee80211com *)ifp;
  struct wlan *w = wlan_of(ifp);
  if (w == NULL || !w->limit_wanted) {
    return 0;
  }
  w->limit_wanted = 0;
  w->limit_taken = 1;
  w->limit_count = ic->ic_scan_count;
  memcpy(channels, w->limit, sizeof(w->limit));
  return 1;
}

/*
 * Asks the driver to limit its next scan to the radio's channels among `frequencies`. False when
 * it cannot, or none of them is the radio's, when the scan covers every channel.
 */
static int wlan_limit_scan(struct wlan *w, const uint16_t *frequencies, size_t count) {
  struct ieee80211com *ic = (struct ieee80211com *)w->ifp;
  int any = 0;
  if (!w->limits_scans) {
    return 0;
  }
  memset(w->limit, 0, sizeof(w->limit));
  for (size_t i = 0; i < count; ++i) {
    int channel = ieee80211_mhz2ieee(frequencies[i], 0);
    if (channel > 0 && channel <= IEEE80211_CHAN_MAX && channel < BSD_WLAN_CHANNEL_BYTES * NBBY &&
        ic->ic_channels[channel].ic_freq == frequencies[i] && ic->ic_channels[channel].ic_flags) {
      setbit(w->limit, channel);
      any = 1;
    }
  }
  w->limit_wanted = any;
  w->limit_taken = 0;
  return any;
}

void bsd_wlan_set_end_scan(struct ifnet *ifp, int (*end_scan)(struct ifnet *)) {
  struct wlan *w = wlan_of(ifp);
  if (w != NULL) {
    w->end_scan = end_scan;
  }
}

void bsd_wlan_address(struct ifnet *ifp, uint8_t address[6]) {
  memcpy(address, ((struct ieee80211com *)ifp)->ic_myaddr, IEEE80211_ADDR_LEN);
}

size_t bsd_wlan_channels(struct ifnet *ifp, struct bsd_wlan_channel *channels, size_t capacity) {
  struct ieee80211com *ic = (struct ieee80211com *)ifp;
  size_t count = 0;
  for (int i = 1; i <= IEEE80211_CHAN_MAX && count < capacity; ++i) {
    if (ic->ic_channels[i].ic_flags != 0) {
      wlan_channel(ic, &ic->ic_channels[i], &channels[count++]);
    }
  }
  return count;
}

int bsd_wlan_scan(struct ifnet *ifp, const uint8_t *ssid, size_t ssid_length,
                  const uint16_t *frequencies, size_t frequency_count,
                  struct bsd_wlan_network *networks, size_t capacity, size_t *count) {
  struct ieee80211com *ic = (struct ieee80211com *)ifp;
  struct wlan *w = wlan_of(ifp);
  int error;

  if (ssid_length > IEEE80211_NWID_LEN) {
    return EINVAL;
  }
  if (w->killed) {
    return EPERM;
  }
  if (ssid_length != 0 && w->wanted) {
    return EBUSY;
  }

  /*
   * Not joined to anything: scan once. With no network name set nothing matches, so a radio
   * brought up for this only scans. Probing for a name sets it, so the scan's probe requests carry
   * it, and sets the radio's own address as the only access point it may join, which none has.
   * Joined, report what the radio has heard; a background scan, where the driver has one, keeps
   * that current. A radio brought up only to scan stays up for WLAN_LINGER_SEC afterwards, so the
   * join that usually follows starts from it, and then goes down, so it is off while no network is
   * wanted. A probe goes down at once, since putting the name back would restart a radio still up.
   */
  int brought_up = 0;
  if (w->lingering) {
    brought_up = 1;
    wlan_linger(w, 0);
  }
  if (ic->ic_state != IEEE80211_S_RUN) {
    if (ssid_length != 0) {
      if ((error = wlan_set_bssid(ifp, ic->ic_myaddr)) != 0 ||
          (error = wlan_set_nwid(ifp, ssid, ssid_length)) != 0) {
        wlan_set_bssid(ifp, NULL);
        return error;
      }
    } else if (!(ifp->if_flags & IFF_UP)) {
      if ((error = wlan_set_nwid(ifp, NULL, 0)) != 0) {
        return error;
      }
    }

    /*
     * A limited scan is the driver's next. Bringing the radio up starts one; a radio already
     * scanning starts one as the scan under way ends, at once where the driver can end it.
     */
    int limited = ssid_length == 0 && frequency_count != 0 &&
                  wlan_limit_scan(w, frequencies, frequency_count);
    if (!(ifp->if_flags & IFF_UP)) {
      brought_up = 1;
      if ((error = wlan_set_up(ifp, 1)) != 0) {
        w->limit_wanted = 0;
        wlan_set_up(ifp, 0);
        return error;
      }
    } else if (limited && ic->ic_state == IEEE80211_S_SCAN && w->end_scan != NULL) {
      w->end_scan(ifp);
    }

    /*
     * Changing the name restarted the scan, which counts from zero. A limited scan is waited for
     * from when the driver took the limit, since another scan may end before it starts.
     */
    uint8_t before = ssid_length != 0 ? 0 : ic->ic_scan_count;
    uint64_t start = nsecuptime();
    while (ic->ic_state == IEEE80211_S_SCAN && nsecuptime() - start < WLAN_SCAN_LIMIT &&
           (limited ? !w->limit_taken || ic->ic_scan_count == w->limit_count
                    : ic->ic_scan_count == before)) {
      tsleep_nsec(&ic->ic_scan_count, PWAIT, "wlanscan", MSEC_TO_NSEC(50));
    }
    w->limit_wanted = 0;
    w->limit_taken = 0;
  }

  struct ieee80211_node *ni;
  size_t written = 0;
  RBT_FOREACH(ni, ieee80211_tree, &ic->ic_tree) {
    if (written == capacity) {
      break;
    }
    if (ni->ni_chan == NULL || ni->ni_chan == IEEE80211_CHAN_ANYC ||
        !(ni->ni_capinfo & IEEE80211_CAPINFO_ESS)) {
      continue;
    }
    struct bsd_wlan_network *network = &networks[written++];
    memset(network, 0, sizeof(*network));
    network->ssid_length = ni->ni_esslen;
    memcpy(network->ssid, ni->ni_essid, ni->ni_esslen);
    memcpy(network->bssid, ni->ni_bssid, IEEE80211_ADDR_LEN);
    wlan_channel(ic, ni->ni_chan, &network->channel);
    network->signal = wlan_signal(w, ic, ni);
    network->security = wlan_security(ni);
    network->bits_per_second = wlan_rate(&ni->ni_rates, -1);
  }
  *count = written;

  /*
   * A join asked for while this slept replaced the name and keeps the radio up; otherwise leave it
   * scanning for a while, or after a probe take it down before putting the name back.
   */
  if (brought_up && !w->wanted && (ifp->if_flags & IFF_UP)) {
    if (ssid_length == 0) {
      wlan_linger(w, 1);
    } else {
      wlan_set_up(ifp, 0);
    }
  }
  if (ssid_length != 0 && !w->wanted) {
    wlan_set_nwid(ifp, NULL, 0);
    wlan_set_bssid(ifp, NULL);
  }
  return 0;
}

int bsd_wlan_join(struct ifnet *ifp, const uint8_t *ssid, size_t ssid_length, const uint8_t *bssid,
                  int security, const uint8_t *pmk) {
  struct ieee80211com *ic = (struct ieee80211com *)ifp;
  struct wlan *w = wlan_of(ifp);
  int error;

  if (ssid_length == 0 || ssid_length > IEEE80211_NWID_LEN) {
    return EINVAL;
  }
  if (security != BSD_WLAN_OPEN && security != BSD_WLAN_WPA2_PERSONAL) {
    return EOPNOTSUPP;
  }

  w->wanted = 0;
  w->giving_up = 0;

  /*
   * A radio a scan left up is scanning with no name to match, and has heard what the scan
   * reported. Joining it needs only the new settings, which net80211 takes without the driver's
   * restart, and the end of the scan under way, where net80211 chooses from what it has heard:
   * at once where the driver can end it, otherwise as it finishes.
   */
  if (w->lingering && !w->killed && ic->ic_state == IEEE80211_S_SCAN &&
      (ifp->if_flags & (IFF_UP | IFF_RUNNING)) == (IFF_UP | IFF_RUNNING)) {
    wlan_linger(w, 0);
    if ((error = wlan_set_nwid_with(wlan_ioctl_running, ifp, ssid, ssid_length)) != 0 ||
        (error = wlan_set_wpa_with(wlan_ioctl_running, ifp,
                                   security == BSD_WLAN_WPA2_PERSONAL ? pmk : NULL)) != 0 ||
        (error = wlan_set_bssid_with(wlan_ioctl_running, ifp, bssid)) != 0) {
      wlan_set_down(ifp);
      return error;
    }
    wlan_fail(w, BSD_WLAN_FAILURE_NONE, 0);
    w->wanted = 1;
    w->handshake_timeouts = 0;
    /*
     * The scans count from zero and probe for the name, as when ieee80211_begin_scan starts a radio
     * brought up: a network that hides its name was heard without it, and is found only by asking.
     * net80211 stops probing at the end of a scan once the count is past zero.
     */
    ic->ic_scan_count = 0;
    w->join_scans = 0;
    ic->ic_flags |= IEEE80211_F_ASCAN;
    if (w->end_scan != NULL) {
      w->end_scan(ifp);
    }
    wlan_changed(w);
    return 0;
  }

  wlan_linger(w, 0);
  wlan_set_down(ifp);
  if ((error = wlan_set_nwid(ifp, ssid, ssid_length)) != 0 ||
      (error = wlan_set_wpa(ifp, security == BSD_WLAN_WPA2_PERSONAL ? pmk : NULL)) != 0 ||
      (error = wlan_set_bssid(ifp, bssid)) != 0) {
    return error;
  }

  wlan_fail(w, BSD_WLAN_FAILURE_NONE, 0);
  w->wanted = 1;
  w->join_scans = 0;
  w->handshake_timeouts = 0;
  error = wlan_set_up(ifp, 1);
  /*
   * Bringing the radio up starts a scan, which counts from zero. A radio its switch holds off fails
   * to come up but stays marked up, and the driver brings it up once the switch is released.
   */
  w->join_scans = ic->ic_scan_count;
  if (w->killed) {
    error = 0;
  }
  wlan_changed(w);
  return error;
}

int bsd_wlan_configure(struct ifnet *ifp, const uint8_t *ssid, size_t ssid_length,
                       const uint8_t *pmk) {
  if (ssid_length > IEEE80211_NWID_LEN) {
    return EINVAL;
  }
  int error = wlan_set_nwid(ifp, ssid, ssid_length);
  return error != 0 ? error : wlan_set_wpa(ifp, pmk);
}

int bsd_wlan_leave(struct ifnet *ifp) {
  struct wlan *w = wlan_of(ifp);
  w->wanted = 0;
  w->giving_up = 0;
  wlan_linger(w, 0);
  int error = wlan_set_down(ifp);
  wlan_set_wpa(ifp, NULL);
  wlan_set_nwid(ifp, NULL, 0);
  wlan_changed(w);
  return error;
}

void bsd_wlan_set_measures(struct ifnet *ifp) {
  struct wlan *w = wlan_of(ifp);
  if (w != NULL) {
    w->measures = 1;
  }
}

int bsd_wlan_measures(struct ifnet *ifp) { return wlan_of(ifp)->measures; }

void bsd_wlan_measure(struct ifnet *ifp) {
  /* A driver that asks its firmware does when asked about a node, as ifconfig(8) has it. */
  struct ieee80211_nodereq node;
  memset(&node, 0, sizeof(node));
  memcpy(node.nr_macaddr, ((struct ieee80211com *)ifp)->ic_bss->ni_macaddr, IEEE80211_ADDR_LEN);
  wlan_ioctl(ifp, SIOCG80211NODE, &node);
}

void bsd_wlan_read_status(struct ifnet *ifp, struct bsd_wlan_status *status) {
  struct ieee80211com *ic = (struct ieee80211com *)ifp;
  struct wlan *w = wlan_of(ifp);
  struct ieee80211_node *ni = ic->ic_bss;

  memset(status, 0, sizeof(*status));
  status->link_up = LINK_STATE_IS_UP(ifp->if_link_state) && ic->ic_state == IEEE80211_S_RUN;
  if (!w->wanted) {
    status->state = BSD_WLAN_IDLE;
  } else {
    status->state = status->link_up ? BSD_WLAN_JOINED : BSD_WLAN_JOINING;
  }

  if (w->wanted) {
    status->ssid_length = (uint8_t)ic->ic_des_esslen;
    memcpy(status->ssid, ic->ic_des_essid, ic->ic_des_esslen);
  }
  if (w->wanted && ni != NULL && ic->ic_state >= IEEE80211_S_AUTH && ni->ni_chan != NULL &&
      ni->ni_chan != IEEE80211_CHAN_ANYC) {
    status->has_bss = 1;
    memcpy(status->bssid, ni->ni_bssid, IEEE80211_ADDR_LEN);
    wlan_channel(ic, ni->ni_chan, &status->channel);
    status->signal = wlan_signal(w, ic, ni);
    if (ic->ic_state == IEEE80211_S_RUN) {
      wlan_rate_of(w, ni, status);
    } else {
      status->bits_per_second = wlan_rate(&ni->ni_rates, ni->ni_txrate);
    }
  }

  status->failure = w->failure;
  status->reason = w->reason;
  status->radio_off = (uint8_t)w->killed;
  if (w->wanted && w->failure == BSD_WLAN_FAILURE_NONE && ic->ic_state == IEEE80211_S_SCAN &&
      (uint8_t)(ic->ic_scan_count - w->join_scans) >= WLAN_NOT_FOUND_SCANS) {
    status->failure = BSD_WLAN_FAILURE_NOT_FOUND;
  }
}

/* A wrong key ends the join rather than repeating it, which would only fail the same way. */
static void wlan_give_up(void *argument) {
  struct wlan *w = argument;
  if (!w->giving_up) {
    return;
  }
  uint8_t failure = w->give_up_failure;
  uint16_t reason = w->give_up_reason;
  bsd_wlan_leave(w->ifp);
  wlan_fail(w, failure, reason);
  wlan_changed(w);
}

static struct task wlan_give_up_task[nitems(wlans)];

/*
 * What a vendored driver compiled with -Dieee80211_inputm=bsd_wlan_inputm calls in place of
 * net80211's, so its frames pass bsd_wlan_observe as the simulator's do without changing it.
 */
void bsd_wlan_inputm(struct ifnet *ifp, struct mbuf *m, struct ieee80211_node *ni,
                     struct ieee80211_rxinfo *rxi, struct mbuf_list *ml) {
  bsd_wlan_observe(ifp, m);
  ieee80211_inputm(ifp, m, ni, rxi, ml);
}

void bsd_wlan_observe(struct ifnet *ifp, struct mbuf *m) {
  struct ieee80211com *ic = (struct ieee80211com *)ifp;
  struct wlan *w = wlan_of(ifp);
  if (w == NULL || !w->wanted || ic->ic_opmode != IEEE80211_M_STA || ic->ic_bss == NULL) {
    return;
  }
  /* Every frame read here carries a two-byte field after the header; the others are checked. */
  int body_length = m->m_len - (int)sizeof(struct ieee80211_frame);
  if (body_length < 2) {
    return;
  }

  const struct ieee80211_frame *wh = mtod(m, const struct ieee80211_frame *);
  if ((wh->i_fc[0] & IEEE80211_FC0_TYPE_MASK) != IEEE80211_FC0_TYPE_MGT ||
      !IEEE80211_ADDR_EQ(wh->i_addr1, ic->ic_myaddr) ||
      !IEEE80211_ADDR_EQ(wh->i_addr2, ic->ic_bss->ni_bssid)) {
    return;
  }

  const uint8_t *body = (const uint8_t *)&wh[1];
  switch (wh->i_fc[0] & IEEE80211_FC0_SUBTYPE_MASK) {
  case IEEE80211_FC0_SUBTYPE_DEAUTH:
  case IEEE80211_FC0_SUBTYPE_DISASSOC: {
    uint16_t reason = (uint16_t)(body[0] | (body[1] << 8));
    /* net80211 ignores this during a background scan; see wlan_bgscan_stuck. */
    if ((ic->ic_flags & IEEE80211_F_BGSCAN) && ic->ic_state == IEEE80211_S_RUN) {
      timeout_add_sec(&w->bgscan_watch, WLAN_BGSCAN_ENDED_LIMIT_SEC);
    }
    int handshaking = (ic->ic_flags & IEEE80211_F_RSNON) && !ic->ic_bss->ni_port_valid;
    if (handshaking &&
        (reason == IEEE80211_REASON_4WAY_TIMEOUT || reason == IEEE80211_REASON_GROUP_TIMEOUT) &&
        ++w->handshake_timeouts >= WLAN_WRONG_KEY_TIMEOUTS) {
      wlan_fail(w, BSD_WLAN_FAILURE_WRONG_KEY, reason);
      w->giving_up = 1;
      w->give_up_failure = BSD_WLAN_FAILURE_WRONG_KEY;
      w->give_up_reason = reason;
      struct task *t = &wlan_give_up_task[w - wlans];
      task_set(t, wlan_give_up, w);
      task_add(wlan_tq, t);
    } else {
      wlan_fail(w, BSD_WLAN_FAILURE_DEAUTHENTICATED, reason);
    }
    break;
  }
  case IEEE80211_FC0_SUBTYPE_AUTH: {
    /* Algorithm, sequence, then status. */
    if (body_length < 6) {
      break;
    }
    uint16_t code = (uint16_t)(body[4] | (body[5] << 8));
    if (code != 0) {
      wlan_fail(w, BSD_WLAN_FAILURE_REJECTED, code);
    }
    break;
  }
  case IEEE80211_FC0_SUBTYPE_ASSOC_RESP:
  case IEEE80211_FC0_SUBTYPE_REASSOC_RESP: {
    /* Capabilities, then status. */
    if (body_length < 4) {
      break;
    }
    uint16_t code = (uint16_t)(body[2] | (body[3] << 8));
    if (code != 0) {
      wlan_fail(w, BSD_WLAN_FAILURE_REJECTED, code);
    }
    break;
  }
  default:
    break;
  }
}

struct wlan_deferred {
  struct task task;
  void (*function)(void *);
  void *argument;
};

static void wlan_run_deferred(void *argument) {
  struct wlan_deferred *deferred = argument;
  void (*function)(void *) = deferred->function;
  void *function_argument = deferred->argument;
  free(deferred, M_DEVBUF, sizeof(*deferred));
  function(function_argument);
}

int bsd_wlan_defer(void (*function)(void *), void *argument) {
  KERNEL_ASSERT_LOCKED();
  if (wlan_tq == NULL) {
    wlan_tq = taskq_create("wlanctl", 1, IPL_NET, 0);
    if (wlan_tq == NULL) {
      return ENOMEM;
    }
  }
  struct wlan_deferred *deferred = malloc(sizeof(*deferred), M_DEVBUF, M_NOWAIT | M_ZERO);
  if (deferred == NULL) {
    return ENOMEM;
  }
  deferred->function = function;
  deferred->argument = argument;
  task_set(&deferred->task, wlan_run_deferred, deferred);
  task_add(wlan_tq, &deferred->task);
  return 0;
}
