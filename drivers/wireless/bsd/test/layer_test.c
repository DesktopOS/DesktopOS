/*
 * The compatibility layer's own checks, compiled in the OpenBSD environment so they reach the same
 * interfaces net80211 does. The native test and the suite's program run them alike; see
 * drivers/wireless.md, Testing.
 */
#include <sys/mbuf.h>
#include <sys/param.h>
#include <sys/rwlock.h>
#include <sys/socket.h>
#include <sys/sockio.h>
#include <sys/systm.h>
#include <sys/task.h>
#include <sys/timeout.h>

#include <net/if.h>
#include <net/if_media.h>
#include <netinet/if_ether.h>
#include <netinet/in.h>

#include <crypto/aes.h>
#include <crypto/cmac.h>
#include <crypto/hmac.h>
#include <crypto/key_wrap.h>
#include <crypto/md5.h>
#include <crypto/sha1.h>
#include <crypto/sha2.h>

#include <net80211/ieee80211_crypto.h>
#include <net80211/ieee80211_ioctl.h>
#include <net80211/ieee80211_var.h>

#include "bsd.h"
#include "host.h"
#include "layer_test.h"

static int failures;

#define CHECK(e)                                                                                   \
  do {                                                                                             \
    if (!(e)) {                                                                                    \
      printf("check failed: %s (%s:%d)\n", #e, __FILE__, __LINE__);                                \
      ++failures;                                                                                  \
    }                                                                                              \
  } while (0)

static void hex(const char *text, uint8_t *bytes, size_t size) {
  for (size_t i = 0; i < size; ++i) {
    unsigned int value;
    char digits[3] = {text[i * 2], text[i * 2 + 1], 0};
    value = 0;
    for (int d = 0; d < 2; ++d) {
      char c = digits[d];
      value = value * 16 + (c <= '9' ? c - '0' : (c | 0x20) - 'a' + 10);
    }
    bytes[i] = (uint8_t)value;
  }
}

static int same(const uint8_t *bytes, const char *expected, size_t size) {
  uint8_t want[64];
  hex(expected, want, size);
  return memcmp(bytes, want, size) == 0;
}

/* Timeouts run in deadline order, not in the order they were added, and a deleted one never runs.
 */
static int fired[4];
static int fired_count;
static uint64_t fired_at[4];

static void record(void *argument) {
  int which = (int)(intptr_t)argument;
  fired_at[which] = bsd_host_uptime();
  fired[fired_count++] = which;
  wakeup(&fired_count);
}

static void check_timeouts(void) {
  struct timeout first, second, third, cancelled;
  timeout_set(&first, record, (void *)0);
  timeout_set(&second, record, (void *)1);
  timeout_set(&third, record, (void *)2);
  timeout_set(&cancelled, record, (void *)3);
  fired_count = 0;

  uint64_t start = bsd_host_uptime();
  CHECK(timeout_add_msec(&first, 30) == 1);
  CHECK(timeout_add_msec(&second, 10) == 1);
  CHECK(timeout_add_msec(&third, 20) == 1);
  CHECK(timeout_add_msec(&cancelled, 15) == 1);
  CHECK(timeout_add_msec(&cancelled, 15) == 0);
  CHECK(timeout_pending(&cancelled));
  CHECK(timeout_del(&cancelled) == 1);
  CHECK(!timeout_pending(&cancelled));

  while (fired_count < 3) {
    if (tsleep_nsec(&fired_count, PWAIT, "test", SEC_TO_NSEC(2)) == EWOULDBLOCK) {
      break;
    }
  }
  CHECK(fired_count == 3);
  CHECK(fired[0] == 1 && fired[1] == 2 && fired[2] == 0);
  CHECK(fired_at[1] - start >= MSEC_TO_NSEC(10));
  CHECK(fired_at[2] - start >= MSEC_TO_NSEC(20));
  CHECK(fired_at[0] - start >= MSEC_TO_NSEC(30));

  tsleep_nsec(&cancelled, PWAIT, "test", MSEC_TO_NSEC(30));
  CHECK(fired_count == 3);
}

/*
 * A task runs on its queue's thread, once however often it is added before it runs, and may sleep,
 * which gives the kernel lock to others: the caller runs while the task sleeps.
 */
static int task_runs;
static int task_saw_caller;
static int caller_ran;

static void sleepy(void *argument) {
  (void)argument;
  ++task_runs;
  tsleep_nsec(&task_runs, PWAIT, "test", MSEC_TO_NSEC(20));
  task_saw_caller = caller_ran;
  wakeup(&task_saw_caller);
}

static void check_tasks(void) {
  struct task t;
  task_set(&t, sleepy, NULL);
  task_runs = 0;
  task_saw_caller = 0;
  caller_ran = 0;

  CHECK(task_add(systq, &t) == 1);
  CHECK(task_add(systq, &t) == 0);
  CHECK(task_pending(&t));

  /* Lets the task start and sleep, then runs beside it. */
  tsleep_nsec(&caller_ran, PWAIT, "test", MSEC_TO_NSEC(5));
  caller_ran = 1;
  taskq_barrier(systq);
  CHECK(task_runs == 1);
  CHECK(task_saw_caller == 1);
  CHECK(!task_pending(&t));

  CHECK(task_add(systq, &t) == 1);
  CHECK(task_del(systq, &t) == 1);
  taskq_barrier(systq);
  CHECK(task_runs == 1);
}

/* A timed sleep ends with EWOULDBLOCK once its time passes, and with 0 when woken. */
static void wake(void *argument) { wakeup(argument); }

static void check_sleep(void) {
  int channel = 0;
  uint64_t start = bsd_host_uptime();
  CHECK(tsleep_nsec(&channel, PWAIT, "test", MSEC_TO_NSEC(10)) == EWOULDBLOCK);
  CHECK(bsd_host_uptime() - start >= MSEC_TO_NSEC(10));

  struct timeout waker;
  timeout_set(&waker, wake, &channel);
  timeout_add_msec(&waker, 5);
  CHECK(tsleep_nsec(&channel, PWAIT, "test", SEC_TO_NSEC(2)) == 0);
}

/* A writer holding a reader-writer lock across a sleep keeps every other writer out. */
static struct rwlock lock = RWLOCK_INITIALIZER("test");
static int holder_done;

static void hold(void *argument) {
  (void)argument;
  rw_enter_write(&lock);
  tsleep_nsec(&holder_done, PWAIT, "test", MSEC_TO_NSEC(20));
  holder_done = 1;
  rw_exit_write(&lock);
}

static void check_rwlock(void) {
  struct task t;
  task_set(&t, hold, NULL);
  holder_done = 0;
  task_add(systq, &t);
  tsleep_nsec(&t, PWAIT, "test", MSEC_TO_NSEC(5));
  CHECK(rw_enter(&lock, RW_WRITE | RW_NOSLEEP) == EBUSY);
  rw_enter_write(&lock);
  CHECK(holder_done == 1);
  rw_exit_write(&lock);
  taskq_barrier(systq);
}

/* Chains: a large frame spans clusters, and copying, splitting and trimming keep its bytes. */
static void check_mbufs(void) {
  static uint8_t frame[3000], copy[3000];
  for (size_t i = 0; i < sizeof(frame); ++i) {
    frame[i] = (uint8_t)(i * 7);
  }
  struct mbuf *m = m_devget((char *)frame, sizeof(frame), 0);
  CHECK(m != NULL);
  if (m == NULL) {
    return;
  }
  CHECK(m->m_pkthdr.len == sizeof(frame));
  m_copydata(m, 0, sizeof(frame), copy);
  CHECK(memcmp(frame, copy, sizeof(frame)) == 0);

  m = m_pullup(m, 100);
  CHECK(m != NULL && m->m_len >= 100);

  struct mbuf *tail = m_split(m, 1000, M_DONTWAIT);
  CHECK(tail != NULL && m->m_pkthdr.len == 1000 && tail->m_pkthdr.len == 2000);
  m_copydata(tail, 0, 2000, copy);
  CHECK(memcmp(frame + 1000, copy, 2000) == 0);
  m_adj(tail, 500);
  CHECK(tail->m_pkthdr.len == 1500);
  m_copydata(tail, 0, 1500, copy);
  CHECK(memcmp(frame + 1500, copy, 1500) == 0);
  m_freem(tail);
  m_freem(m);
}

/* Published vectors for the primitives net80211 builds on. */
static void check_crypto(void) {
  uint8_t key[32], input[64], output[64];

  /* FIPS-197, appendix C.1. */
  AES_CTX aes;
  hex("000102030405060708090a0b0c0d0e0f", key, 16);
  hex("00112233445566778899aabbccddeeff", input, 16);
  AES_Setkey(&aes, key, 16);
  AES_Encrypt(&aes, input, output);
  CHECK(same(output, "69c4e0d86a7b0430d8cdb78070b4c55a", 16));

  /* RFC 3394, section 4.1: wrapping 128 bits with a 128-bit key. */
  aes_key_wrap_ctx wrap;
  aes_key_wrap_set_key(&wrap, key, 16);
  aes_key_wrap(&wrap, input, 2, output);
  CHECK(same(output, "1fa68b0a8112b447aef34bd8fb5a7b829d3e862371d2cfe5", 24));
  uint8_t unwrapped[16];
  CHECK(aes_key_unwrap(&wrap, output, unwrapped, 2) == 0);
  CHECK(memcmp(unwrapped, input, 16) == 0);
  output[3] ^= 1;
  CHECK(aes_key_unwrap(&wrap, output, unwrapped, 2) != 0);

  /* RFC 2202, test case 1. */
  HMAC_SHA1_CTX hmac;
  memset(key, 0x0b, 20);
  HMAC_SHA1_Init(&hmac, key, 20);
  HMAC_SHA1_Update(&hmac, (const uint8_t *)"Hi There", 8);
  HMAC_SHA1_Final(output, &hmac);
  CHECK(same(output, "b617318655057264e28bc0b6fb378c8ef146be00", 20));

  /* RFC 4493, example 2. */
  AES_CMAC_CTX cmac;
  hex("2b7e151628aed2a6abf7158809cf4f3c", key, 16);
  hex("6bc1bee22e409f96e93d7e117393172a", input, 16);
  AES_CMAC_Init(&cmac);
  AES_CMAC_SetKey(&cmac, key);
  AES_CMAC_Update(&cmac, input, 16);
  AES_CMAC_Final(output, &cmac);
  CHECK(same(output, "070a16b46b4d4144f79bdd9dd04a287c", 16));

  /* FIPS 180-2 and RFC 1321: "abc". */
  SHA2_CTX sha;
  SHA256Init(&sha);
  SHA256Update(&sha, (const uint8_t *)"abc", 3);
  SHA256Final(output, &sha);
  CHECK(same(output, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad", 32));
  MD5_CTX md5;
  MD5Init(&md5);
  MD5Update(&md5, (const uint8_t *)"abc", 3);
  MD5Final(output, &md5);
  CHECK(same(output, "900150983cd24fb0d6963f7d28e17f72", 16));
}

/*
 * CCMP through net80211's own code: a data frame encrypted and decrypted again comes back the same,
 * a changed byte fails its MIC, and replaying the frame is refused.
 */
static void check_ccmp(void) {
  static struct ieee80211com ic;
  struct ieee80211_key k;
  memset(&k, 0, sizeof(k));
  k.k_cipher = IEEE80211_CIPHER_CCMP;
  k.k_len = 16;
  for (int i = 0; i < 16; ++i) {
    k.k_key[i] = (uint8_t)(0xc0 + i);
  }
  CHECK(ieee80211_ccmp_set_key(&ic, &k) == 0);

  uint8_t frame[24 + 200];
  memset(frame, 0, sizeof(frame));
  struct ieee80211_frame *wh = (struct ieee80211_frame *)frame;
  wh->i_fc[0] = IEEE80211_FC0_VERSION_0 | IEEE80211_FC0_TYPE_DATA;
  wh->i_fc[1] = IEEE80211_FC1_DIR_TODS;
  for (int i = 0; i < 6; ++i) {
    wh->i_addr1[i] = (uint8_t)(0x10 + i);
    wh->i_addr2[i] = (uint8_t)(0x20 + i);
    wh->i_addr3[i] = (uint8_t)(0x30 + i);
  }
  for (size_t i = 24; i < sizeof(frame); ++i) {
    frame[i] = (uint8_t)i;
  }

  struct mbuf *plain = m_devget((char *)frame, sizeof(frame), 0);
  struct mbuf *sealed = ieee80211_ccmp_encrypt(&ic, plain, &k);
  CHECK(sealed != NULL);
  if (sealed == NULL) {
    return;
  }
  CHECK(sealed->m_pkthdr.len == (int)sizeof(frame) + IEEE80211_CCMP_HDRLEN + IEEE80211_CCMP_MICLEN);

  static uint8_t ciphertext[sizeof(frame) + 16];
  m_copydata(sealed, 0, sealed->m_pkthdr.len, ciphertext);
  int sealed_length = sealed->m_pkthdr.len;
  CHECK(memcmp(ciphertext + 24 + IEEE80211_CCMP_HDRLEN, frame + 24, 16) != 0);

  struct mbuf *opened = ieee80211_ccmp_decrypt(&ic, sealed, &k);
  CHECK(opened != NULL);
  if (opened != NULL) {
    uint8_t back[sizeof(frame)];
    CHECK(opened->m_pkthdr.len == (int)sizeof(frame));
    m_copydata(opened, 0, sizeof(frame), back);
    CHECK(memcmp(back + 24, frame + 24, sizeof(frame) - 24) == 0);
    m_freem(opened);
  }

  /* The same frame again is a replay: its packet number is no longer ahead. */
  struct mbuf *replayed = m_devget((char *)ciphertext, sealed_length, 0);
  CHECK(ieee80211_ccmp_decrypt(&ic, replayed, &k) == NULL);
  CHECK(ic.ic_stats.is_ccmp_replays == 1);

  k.k_rsc[0] = 0;
  ciphertext[sealed_length - 20] ^= 0x40;
  struct mbuf *tampered = m_devget((char *)ciphertext, sealed_length, 0);
  CHECK(ieee80211_ccmp_decrypt(&ic, tampered, &k) == NULL);
  CHECK(ic.ic_stats.is_ccmp_dec_errs == 1);

  ieee80211_ccmp_delete_key(&ic, &k);
}

/*
 * net80211 attaching to an interface, as a driver's attach does, and answering the ioctls a
 * configuration program sends: the network name set and read back.
 */
struct radio {
  struct ieee80211com ic;
  int started;
};

static void radio_start(struct ifnet *ifp) {
  struct radio *radio = ifp->if_softc;
  ++radio->started;
}

static int radio_ioctl(struct ifnet *ifp, u_long command, caddr_t data) {
  return ieee80211_ioctl(ifp, command, data);
}

static void check_attach(void) {
  static struct radio radio;
  struct ieee80211com *ic = &radio.ic;
  struct ifnet *ifp = &ic->ic_if;

  ic->ic_phytype = IEEE80211_T_OFDM;
  ic->ic_opmode = IEEE80211_M_STA;
  ic->ic_state = IEEE80211_S_INIT;
  ic->ic_caps = IEEE80211_C_WEP | IEEE80211_C_RSN | IEEE80211_C_SCANALL;
  ic->ic_sup_rates[IEEE80211_MODE_11G] = ieee80211_std_rateset_11g;
  ic->ic_channels[1].ic_freq = ieee80211_ieee2mhz(1, IEEE80211_CHAN_2GHZ);
  ic->ic_channels[1].ic_flags = IEEE80211_CHAN_G;
  for (int i = 0; i < 6; ++i) {
    ic->ic_myaddr[i] = (uint8_t)(0x02 + i);
  }

  ifp->if_softc = &radio;
  ifp->if_flags = IFF_BROADCAST | IFF_SIMPLEX | IFF_MULTICAST;
  ifp->if_ioctl = radio_ioctl;
  ifp->if_start = radio_start;
  bsd_strlcpy(ifp->if_xname, "sim0", IFNAMSIZ);

  if_attach(ifp);
  ieee80211_ifattach(ifp);
  ieee80211_media_init(ifp, ieee80211_media_change, ieee80211_media_status);

  CHECK(ic->ic_state == IEEE80211_S_INIT);
  CHECK(memcmp(((struct arpcom *)ifp)->ac_enaddr, ic->ic_myaddr, 6) == 0);
  CHECK(ifp->if_output == ieee80211_output);

  struct ifreq ifr;
  struct ieee80211_nwid nwid;
  memset(&nwid, 0, sizeof(nwid));
  memcpy(nwid.i_nwid, "Test", 4);
  nwid.i_len = 4;
  memset(&ifr, 0, sizeof(ifr));
  ifr.ifr_data = (caddr_t)&nwid;
  CHECK(ifp->if_ioctl(ifp, SIOCS80211NWID, (caddr_t)&ifr) == ENETRESET);
  CHECK(ic->ic_des_esslen == 4 && memcmp(ic->ic_des_essid, "Test", 4) == 0);

  memset(&nwid, 0, sizeof(nwid));
  CHECK(ifp->if_ioctl(ifp, SIOCG80211NWID, (caddr_t)&ifr) == 0);
  CHECK(nwid.i_len == 4 && memcmp(nwid.i_nwid, "Test", 4) == 0);

  /* Sending while the interface is down is refused, not queued. */
  uint8_t frame[60];
  memset(frame, 0xff, 12);
  memset(frame + 12, 0x08, 2);
  CHECK(bsd_if_transmit(ifp, frame, sizeof(frame)) == ENETDOWN);
  CHECK(radio.started == 0);

  ieee80211_ifdetach(ifp);
  if_detach(ifp);
}

int bsd_layer_test(void) {
  failures = 0;
  bsd_host_lock();
  check_timeouts();
  check_tasks();
  check_sleep();
  check_rwlock();
  check_mbufs();
  check_crypto();
  check_ccmp();
  check_attach();
  bsd_host_unlock();
  return failures;
}
