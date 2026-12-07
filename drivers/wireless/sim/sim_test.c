/*
 * The simulated medium on the build machine: a station and an access point, net80211 at both
 * ends, through scanning, a wrong key, joining, frames both ways, a group rekey and the access
 * point going away, and a send queue that fills; then probing for a hidden open network and joining
 * it, and roaming between two access points of one network as their signals cross; the radio kill
 * switch; and leaving, which deauthenticates. The suite's useWireless and useWirelessService run
 * the same sequences in the system. See drivers/wireless.md.
 */
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/mbuf.h>
#include <sys/socket.h>

#include <net/if.h>
#include <net/if_media.h>
#include <netinet/in.h>
#include <netinet/if_ether.h>

#include <net80211/ieee80211_var.h>

#include "bsd.h"
#include "host.h"
#include "wlan.h"
#include "sim.h"
#include "sim_test.h"

static int failures;

#define CHECK(e)                                                                                   \
  do {                                                                                             \
    if (!(e)) {                                                                                    \
      printf("check failed: %s (%s:%d)\n", #e, __FILE__, __LINE__);                                \
      ++failures;                                                                                  \
    }                                                                                              \
  } while (0)

/* The last frame each end delivered, by its first bytes. */
static uint8_t station_heard[64];
static size_t station_heard_length;
static uint8_t access_point_heard[64];
static size_t access_point_heard_length;

static void keep(struct mbuf *m, uint8_t *into, size_t *length) {
  size_t size = bsd_mbuf_length(m);
  uint8_t frame[2048];
  if (size <= sizeof(frame)) {
    bsd_mbuf_copy(m, frame);
    *length = size < 64 ? size : 64;
    memcpy(into, frame, *length);
  }
  bsd_mbuf_free(m);
  wakeup(into);
}

static void station_deliver(void *argument, struct mbuf *m) {
  (void)argument;
  keep(m, station_heard, &station_heard_length);
}

static void access_point_deliver(void *argument, struct mbuf *m) {
  (void)argument;
  keep(m, access_point_heard, &access_point_heard_length);
}

/* What status waits sleep on: the station's changes wake them. */
static int status_changed;

static void station_changed(void *argument) {
  (void)argument;
  wakeup(&status_changed);
}

static int rooms;

static void station_room(void *argument) {
  (void)argument;
  ++rooms;
}

static void no_start(struct ifnet *ifp) { (void)ifp; }

/*
 * A radio that has stopped taking frames from its queue, as one whose ring is full has: the program
 * is told there is no room well before the queue would drop a frame, and once, when half of what it
 * may queue has gone, that there is room again.
 */
static void check_room(struct ifnet *station, const uint8_t to[6]) {
  uint8_t frame[60];
  memset(frame, 0, sizeof(frame));
  memcpy(frame, to, 6);
  sim_address(station, frame + 6);
  frame[12] = 0x88;
  frame[13] = 0xb5;

  struct bsd_wlan_sent before, after;
  bsd_wlan_read_sent(station, &before);
  void (*start)(struct ifnet *) = station->if_start;
  station->if_start = no_start;
  unsigned int queued = 0;
  while (queued < IFQ_MAXLEN && bsd_wlan_has_room(station)) {
    CHECK(bsd_if_transmit(station, frame, sizeof(frame)) == 0);
    ++queued;
  }
  CHECK(queued > 0 && queued <= IFQ_MAXLEN / 2);
  CHECK(!bsd_wlan_has_room(station));
  CHECK(rooms == 0);

  for (unsigned int left = queued; left > queued / 2; --left) {
    CHECK(rooms == 0);
    m_freem(ifq_dequeue(&station->if_snd));
  }
  CHECK(rooms == 1);
  CHECK(bsd_wlan_has_room(station));

  station->if_start = start;
  if_start(station);
  CHECK(rooms == 1);
  bsd_wlan_read_sent(station, &after);
  CHECK(after.frames == before.frames + queued);
  CHECK(after.dropped == before.dropped);
}

/* Waits up to `seconds` for the station's status to have `state` and `failure`. */
static int wait_for(struct ifnet *station, uint8_t state, int failure, int seconds) {
  uint64_t start = nsecuptime();
  struct bsd_wlan_status status;
  for (;;) {
    bsd_wlan_read_status(station, &status);
    if (status.state == state && (failure < 0 || status.failure == failure)) {
      return 1;
    }
    if (nsecuptime() - start > SEC_TO_NSEC(seconds)) {
      printf("waited for state %d failure %d; have state %d failure %d reason %d\n", state, failure,
             status.state, status.failure, status.reason);
      return 0;
    }
    tsleep_nsec(&status_changed, PWAIT, "test", MSEC_TO_NSEC(50));
  }
}

/* Waits up to `seconds` for the station to be joined through the access point `bssid`. */
static int wait_for_bssid(struct ifnet *station, const uint8_t bssid[6], int seconds) {
  uint64_t start = nsecuptime();
  struct bsd_wlan_status status;
  for (;;) {
    bsd_wlan_read_status(station, &status);
    if (status.state == BSD_WLAN_JOINED && status.has_bss && memcmp(status.bssid, bssid, 6) == 0) {
      return 1;
    }
    if (nsecuptime() - start > SEC_TO_NSEC(seconds)) {
      printf("waited to join %02x; have state %d through %02x\n", bssid[5], status.state,
             status.bssid[5]);
      return 0;
    }
    tsleep_nsec(&status_changed, PWAIT, "test", MSEC_TO_NSEC(50));
  }
}

/*
 * Waits for what the layer's control thread is doing to finish. A wrong key is reported as soon as
 * it is seen, while the control thread is still giving the join up, which sleeps and then clears
 * the radio's name and key; the driver joins on that thread, after it, and so does this.
 */
static int settled;

static void settle(void *argument) {
  (void)argument;
  settled = 1;
  wakeup(&settled);
}

static void wait_for_control_thread(void) {
  settled = 0;
  CHECK(bsd_wlan_defer(settle, NULL) == 0);
  while (!settled) {
    tsleep_nsec(&settled, PWAIT, "test", MSEC_TO_NSEC(50));
  }
}

/* Whether a scan's results hold `bssid` under the name `ssid`, which may be empty. */
static int scanned(const struct bsd_wlan_network *networks, size_t count, const uint8_t bssid[6],
                   const uint8_t *ssid, size_t ssid_length) {
  for (size_t i = 0; i < count; ++i) {
    if (memcmp(networks[i].bssid, bssid, 6) == 0) {
      return networks[i].ssid_length == ssid_length &&
             memcmp(networks[i].ssid, ssid, ssid_length) == 0;
    }
  }
  return 0;
}

/* Sends a frame from one end and waits for the other to deliver it. */
static int exchange(struct ifnet *from, const uint8_t to[6], uint8_t *heard, size_t *heard_length,
                    uint8_t marker) {
  uint8_t frame[60];
  memset(frame, 0, sizeof(frame));
  memcpy(frame, to, 6);
  sim_address(from, frame + 6);
  frame[12] = 0x88; /* an ethertype nothing else uses: local experimental */
  frame[13] = 0xb5;
  frame[14] = marker;
  *heard_length = 0;
  CHECK(bsd_if_transmit(from, frame, sizeof(frame)) == 0);
  uint64_t start = nsecuptime();
  while (*heard_length == 0 || heard[14] != marker) {
    if (nsecuptime() - start > SEC_TO_NSEC(2)) {
      return 0;
    }
    tsleep_nsec(heard, PWAIT, "test", MSEC_TO_NSEC(50));
  }
  return 1;
}

int sim_test(void) {
  static const uint8_t ssid[] = "SimTest";
  uint8_t pmk[32], wrong[32];
  for (int i = 0; i < 32; ++i) {
    pmk[i] = (uint8_t)(0x40 + i);
    wrong[i] = (uint8_t)(0x80 + i);
  }

  failures = 0;
  bsd_host_lock();

  struct ifnet *station = sim_station();
  CHECK(station != NULL);
  struct bsd_wlan_hooks hooks = {station_deliver, station_changed, station_room, NULL};
  CHECK(bsd_wlan_attach(station, &hooks) == 0);
  bsd_wlan_set_end_scan(station, sim_end_scan);
  bsd_wlan_set_limited_scans(station);

  struct ifnet *access_point =
      sim_access_point_start(ssid, sizeof(ssid) - 1, 6, pmk, 0, access_point_deliver, NULL);
  CHECK(access_point != NULL);
  if (station == NULL || access_point == NULL) {
    bsd_host_unlock();
    return failures;
  }
  uint8_t bssid[6], station_address[6];
  sim_address(access_point, bssid);
  sim_address(station, station_address);
  sim_set_signal(station, access_point, -45);

  struct bsd_wlan_network networks[8];
  size_t count = 0;

  /*
   * A scan limited to some channels takes about one channel's dwell (120 ms) rather than seven: the
   * first, of the access point's channel, bringing the radio up and hearing it; the second ending
   * the scan of every channel the radio, left up, began meanwhile. What the radio hears as the next
   * scan begins may be listed too, so only the time shows the other channels were passed over.
   */
  static const uint16_t channel_6[] = {2437}, channel_48[] = {5240};
  uint64_t began = nsecuptime();
  CHECK(bsd_wlan_scan(station, NULL, 0, channel_6, nitems(channel_6), networks, nitems(networks),
                      &count) == 0);
  CHECK(scanned(networks, count, bssid, ssid, sizeof(ssid) - 1));
  CHECK(nsecuptime() - began < MSEC_TO_NSEC(600));
  began = nsecuptime();
  CHECK(bsd_wlan_scan(station, NULL, 0, channel_48, nitems(channel_48), networks, nitems(networks),
                      &count) == 0);
  CHECK(nsecuptime() - began < MSEC_TO_NSEC(600));

  CHECK(bsd_wlan_scan(station, NULL, 0, NULL, 0, networks, nitems(networks), &count) == 0);
  int heard = 0;
  for (size_t i = 0; i < count; ++i) {
    if (memcmp(networks[i].bssid, bssid, 6) == 0) {
      heard = networks[i].ssid_length == sizeof(ssid) - 1 &&
              memcmp(networks[i].ssid, ssid, sizeof(ssid) - 1) == 0 &&
              networks[i].security == BSD_WLAN_WPA2_PERSONAL && networks[i].channel.number == 6 &&
              networks[i].signal == -45;
    }
  }
  CHECK(heard);
  /*
   * Brought up only to scan, the radio stays up, joined to nothing, so the join that follows starts
   * from it: it chooses the access point the scan heard without starting the radio again.
   */
  struct bsd_wlan_status lingering;
  bsd_wlan_read_status(station, &lingering);
  CHECK((station->if_flags & IFF_RUNNING) && lingering.state == BSD_WLAN_IDLE);

  /* A wrong key is given up on, which leaves the network and takes the radio down. */
  CHECK(bsd_wlan_join(station, ssid, sizeof(ssid) - 1, NULL, BSD_WLAN_WPA2_PERSONAL, wrong) == 0);
  CHECK(wait_for(station, BSD_WLAN_IDLE, BSD_WLAN_FAILURE_WRONG_KEY, 10));
  wait_for_control_thread();
  CHECK(!(station->if_flags & IFF_UP));

  CHECK(bsd_wlan_join(station, ssid, sizeof(ssid) - 1, NULL, BSD_WLAN_WPA2_PERSONAL, pmk) == 0);
  CHECK(wait_for(station, BSD_WLAN_JOINED, BSD_WLAN_FAILURE_NONE, 10));

  static const uint8_t broadcast[6] = {0xff, 0xff, 0xff, 0xff, 0xff, 0xff};
  CHECK(exchange(station, broadcast, access_point_heard, &access_point_heard_length, 1));
  check_room(station, broadcast);
  CHECK(exchange(access_point, station_address, station_heard, &station_heard_length, 2));

  sim_rekey(access_point);
  tsleep_nsec(&failures, PWAIT, "test", MSEC_TO_NSEC(500));
  CHECK(exchange(access_point, broadcast, station_heard, &station_heard_length, 3));

  /*
   * The kill switch stops the radio without counting the network lost, refuses scans, and lets it
   * rejoin once released.
   */
  sim_set_killed(station, 1);
  struct bsd_wlan_status killed;
  bsd_wlan_read_status(station, &killed);
  CHECK(killed.radio_off && !killed.link_up && killed.state == BSD_WLAN_JOINING &&
        killed.failure == BSD_WLAN_FAILURE_NONE);
  CHECK(bsd_wlan_scan(station, NULL, 0, NULL, 0, networks, nitems(networks), &count) == EPERM);
  sim_set_killed(station, 0);
  CHECK(wait_for(station, BSD_WLAN_JOINED, BSD_WLAN_FAILURE_NONE, 10));
  bsd_wlan_read_status(station, &killed);
  CHECK(!killed.radio_off);

  sim_access_point_stop(access_point);
  CHECK(wait_for(station, BSD_WLAN_JOINING, BSD_WLAN_FAILURE_LOST, 20));

  CHECK(bsd_wlan_leave(station) == 0);
  CHECK(wait_for(station, BSD_WLAN_IDLE, -1, 2));

  /* A hidden open network: heard without its name until probed for, which does not join it. */
  static const uint8_t hidden_ssid[] = "SimHidden";
  struct ifnet *hidden = sim_access_point_start(hidden_ssid, sizeof(hidden_ssid) - 1, 11, NULL, 1,
                                                access_point_deliver, NULL);
  CHECK(hidden != NULL);
  if (hidden != NULL) {
    uint8_t hidden_bssid[6];
    sim_address(hidden, hidden_bssid);
    CHECK(bsd_wlan_scan(station, NULL, 0, NULL, 0, networks, nitems(networks), &count) == 0);
    CHECK(scanned(networks, count, hidden_bssid, NULL, 0));
    CHECK(bsd_wlan_scan(station, hidden_ssid, sizeof(hidden_ssid) - 1, NULL, 0, networks,
                        nitems(networks), &count) == 0);
    CHECK(scanned(networks, count, hidden_bssid, hidden_ssid, sizeof(hidden_ssid) - 1));
    struct bsd_wlan_status status;
    bsd_wlan_read_status(station, &status);
    CHECK(status.state == BSD_WLAN_IDLE);

    CHECK(bsd_wlan_join(station, hidden_ssid, sizeof(hidden_ssid) - 1, NULL, BSD_WLAN_OPEN, NULL) ==
          0);
    CHECK(wait_for_bssid(station, hidden_bssid, 10));
    CHECK(bsd_wlan_scan(station, hidden_ssid, sizeof(hidden_ssid) - 1, NULL, 0, networks,
                        nitems(networks), &count) == EBUSY);
    CHECK(bsd_wlan_leave(station) == 0);
    sim_access_point_stop(hidden);
  }

  /*
   * Roaming: two access points of one network, the first heard well and the second barely. When
   * their signals cross, the station's background scan finds the second and moves to it.
   */
  static const uint8_t roam_ssid[] = "SimRoam";
  struct ifnet *first = sim_access_point_start(roam_ssid, sizeof(roam_ssid) - 1, 6, pmk, 0,
                                               access_point_deliver, NULL);
  struct ifnet *second = sim_access_point_start(roam_ssid, sizeof(roam_ssid) - 1, 40, pmk, 0,
                                                access_point_deliver, NULL);
  CHECK(first != NULL && second != NULL);
  if (first != NULL && second != NULL) {
    uint8_t first_bssid[6], second_bssid[6];
    sim_address(first, first_bssid);
    sim_address(second, second_bssid);
    sim_set_signal(station, first, -45);
    sim_set_signal(station, second, -85);
    CHECK(bsd_wlan_join(station, roam_ssid, sizeof(roam_ssid) - 1, NULL, BSD_WLAN_WPA2_PERSONAL,
                        pmk) == 0);
    CHECK(wait_for_bssid(station, first_bssid, 10));

    sim_set_signal(station, first, -85);
    sim_set_signal(station, second, -45);
    CHECK(wait_for_bssid(station, second_bssid, 15));
    struct bsd_wlan_status status;
    bsd_wlan_read_status(station, &status);
    CHECK(status.failure == BSD_WLAN_FAILURE_NONE && status.channel.number == 40);
    CHECK(exchange(station, broadcast, access_point_heard, &access_point_heard_length, 4));
    CHECK(exchange(second, station_address, station_heard, &station_heard_length, 5));

    /* Leaving tells the access point, which ends the association rather than waiting it out. */
    CHECK(bsd_wlan_leave(station) == 0);
    tsleep_nsec(&failures, PWAIT, "test", MSEC_TO_NSEC(200));
    struct ieee80211_node *left =
        ieee80211_find_node((struct ieee80211com *)second, station_address);
    CHECK(left == NULL || left->ni_associd == 0);
  }
  if (first != NULL) {
    sim_access_point_stop(first);
  }
  if (second != NULL) {
    sim_access_point_stop(second);
  }

  bsd_host_unlock();
  return failures;
}
