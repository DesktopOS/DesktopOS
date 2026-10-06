/*
 * The simulated medium on the build machine: a station and an access point, net80211 at both
 * ends, through scanning, a wrong key, joining, frames both ways, a group rekey and the access
 * point going away. The suite's useWireless runs the same sequence in the system, through the
 * driver and the network service. See drivers/wireless.md.
 */
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/mbuf.h>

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
  struct bsd_wlan_hooks hooks = {station_deliver, station_changed, NULL};
  CHECK(bsd_wlan_attach(station, &hooks) == 0);

  struct ifnet *access_point =
      sim_access_point_start(ssid, sizeof(ssid) - 1, 6, pmk, access_point_deliver, NULL);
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
  CHECK(bsd_wlan_scan(station, networks, nitems(networks), &count) == 0);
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

  CHECK(bsd_wlan_join(station, ssid, sizeof(ssid) - 1, NULL, BSD_WLAN_WPA2_PERSONAL, wrong) == 0);
  CHECK(wait_for(station, BSD_WLAN_IDLE, BSD_WLAN_FAILURE_WRONG_KEY, 10));

  CHECK(bsd_wlan_join(station, ssid, sizeof(ssid) - 1, NULL, BSD_WLAN_WPA2_PERSONAL, pmk) == 0);
  CHECK(wait_for(station, BSD_WLAN_JOINED, BSD_WLAN_FAILURE_NONE, 10));

  static const uint8_t broadcast[6] = {0xff, 0xff, 0xff, 0xff, 0xff, 0xff};
  CHECK(exchange(station, broadcast, access_point_heard, &access_point_heard_length, 1));
  CHECK(exchange(access_point, station_address, station_heard, &station_heard_length, 2));

  sim_rekey(access_point);
  tsleep_nsec(&failures, PWAIT, "test", MSEC_TO_NSEC(500));
  CHECK(exchange(access_point, broadcast, station_heard, &station_heard_length, 3));

  sim_access_point_stop(access_point);
  CHECK(wait_for(station, BSD_WLAN_JOINING, BSD_WLAN_FAILURE_LOST, 20));

  CHECK(bsd_wlan_leave(station) == 0);
  CHECK(wait_for(station, BSD_WLAN_IDLE, -1, 2));

  bsd_host_unlock();
  return failures;
}
