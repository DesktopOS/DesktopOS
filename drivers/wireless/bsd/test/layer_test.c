/*
 * The compatibility layer's own checks, compiled in the OpenBSD environment so they reach the same
 * interfaces net80211 does. The native test and the suite's program run them alike; see
 * drivers/wireless.md, Testing.
 */
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/device.h>
#include <sys/mbuf.h>
#include <sys/rwlock.h>
#include <sys/socket.h>
#include <sys/sockio.h>
#include <sys/task.h>
#include <sys/timeout.h>

#include <machine/bus.h>
#include <dev/pci/pcidevs.h>
#include <dev/pci/pcireg.h>
#include <dev/pci/pcivar.h>

#include <net/if.h>
#include <net/if_media.h>
#include <netinet/in.h>
#include <netinet/if_ether.h>

#include <crypto/aes.h>
#include <crypto/cmac.h>
#include <crypto/md5.h>
#include <crypto/sha1.h>
#include <crypto/sha2.h>
#include <crypto/hmac.h>
#include <crypto/key_wrap.h>

#include <net80211/ieee80211_var.h>
#include <net80211/ieee80211_crypto.h>
#include <net80211/ieee80211_ioctl.h>

#include "bsd.h"
#include "host.h"
#include "layer_test.h"
#include "wlan.h"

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
/* DELAY waits at least as long as asked, both spinning and sleeping, as drivers polling expect. */
static void check_delay(void) {
  uint64_t start = bsd_host_uptime();
  for (int i = 0; i < 100; ++i) {
    DELAY(10);
  }
  uint64_t spun = bsd_host_uptime() - start;
  CHECK(spun >= USEC_TO_NSEC(1000));

  start = bsd_host_uptime();
  DELAY(5000);
  CHECK(bsd_host_uptime() - start >= USEC_TO_NSEC(5000));
}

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

/*
 * net80211 negotiating 802.11ax, for a radio that offers it on a 5 GHz channel, with an access
 * point's HE Capabilities and HE Operation, and the rates the layer reports of it.
 */
static void check_he(void) {
  static const uint8_t capabilities[] = {
      0x01, 0x00, 0x08, 0x12, 0x00, 0x10, 0x4c, 0x20, 0x02, 0xc0, 0x00, 0x5b, 0x81,
      0x00, 0x00, 0xcc, 0x00, 0xaa, 0xff, 0xaa, 0xff, 0xaa, 0xff, 0xaa, 0xff,
  };
  static const uint8_t operation[] = {0x04, 0x00, 0x01, 0x04, 0xfc, 0xff};
  static struct radio radio;
  struct ieee80211com *ic = &radio.ic;
  struct ifnet *ifp = &ic->ic_if;

  ic->ic_phytype = IEEE80211_T_OFDM;
  ic->ic_opmode = IEEE80211_M_STA;
  ic->ic_state = IEEE80211_S_INIT;
  ic->ic_caps = IEEE80211_C_QOS | IEEE80211_C_RSN | IEEE80211_C_SCANALL;
  ic->ic_sup_mcs[0] = 0xff;
  ic->ic_sup_rates[IEEE80211_MODE_11A] = ieee80211_std_rateset_11a;
  ic->ic_channels[36].ic_freq = ieee80211_ieee2mhz(36, IEEE80211_CHAN_5GHZ);
  ic->ic_channels[36].ic_flags = IEEE80211_CHAN_A | IEEE80211_CHAN_HT;
  ic->ic_channels[36].ic_xflags = IEEE80211_CHANX_HE;
  ic->ic_he_rxmcs_80 = ic->ic_he_txmcs_80 = 0xfffa;
  ic->ic_myaddr[0] = 0x02;

  ifp->if_softc = &radio;
  ifp->if_flags = IFF_BROADCAST | IFF_SIMPLEX | IFF_MULTICAST;
  ifp->if_ioctl = radio_ioctl;
  ifp->if_start = radio_start;
  bsd_strlcpy(ifp->if_xname, "sim0", IFNAMSIZ);
  if_attach(ifp);
  ieee80211_ifattach(ifp);
  ieee80211_media_init(ifp, ieee80211_media_change, ieee80211_media_status);
  CHECK(ic->ic_modecaps & (1 << IEEE80211_MODE_11AX));
  CHECK(ic->ic_flags & IEEE80211_F_HEON);

  struct ieee80211_node *ni = ic->ic_bss;
  ni->ni_chan = &ic->ic_channels[36];
  ni->ni_flags |= IEEE80211_NODE_HT;
  ieee80211_he_negotiate(ic, ni);
  CHECK(!(ni->ni_flags & IEEE80211_NODE_HE));
  ieee80211_setup_hecaps(ni, capabilities, sizeof(capabilities));
  CHECK(ieee80211_setup_heop(ni, operation, sizeof(operation), 1));
  ieee80211_he_negotiate(ic, ni);
  CHECK(ni->ni_flags & IEEE80211_NODE_HE);
  CHECK((ni->ni_he_oper_params[3] & 0x3f) == 4);
  CHECK(ni->ni_he_rxmcs_80 == 0xffaa && ni->ni_he_rxmcs_160 == 0xffaa);

  ic->ic_channels[36].ic_xflags = 0;
  ieee80211_he_negotiate(ic, ni);
  CHECK(!(ni->ni_flags & IEEE80211_NODE_HE));

  ieee80211_ifdetach(ifp);
  if_detach(ifp);

  /* The standard's tables give these as 1201.0, 8.6 and 121.9 Mb/s. */
  CHECK(bsd_wlan_he_rate(11, 2, 80, 8) / 100000 == 12009);
  CHECK(bsd_wlan_he_rate(0, 1, 20, 8) / 100000 == 86);
  CHECK(bsd_wlan_he_rate(11, 1, 20, 32) / 100000 == 1218);
  CHECK(bsd_wlan_he_rate(12, 1, 20, 8) == 0);
  CHECK(bsd_wlan_he_rate(0, 1, 320, 8) == 0);
}

/*
 * Device memory for the bus_dma checks: a buffer whose bus addresses are not its own, so a map
 * that loaded without translating would show it.
 */
#define TEST_DMA_SIZE (64 * 1024)
#define TEST_DMA_BUS 0x40000000ULL
static uint8_t test_dma[TEST_DMA_SIZE] __attribute__((aligned(PAGE_SIZE)));
static size_t test_dma_used;

static void *test_dma_allocate(size_t size, size_t alignment, uint64_t *address) {
  size_t at = (test_dma_used + alignment - 1) & ~(alignment - 1);
  if (at + size > TEST_DMA_SIZE) {
    return NULL;
  }
  test_dma_used = at + size;
  memset(test_dma + at, 0, size);
  *address = TEST_DMA_BUS + at;
  return test_dma + at;
}

static void test_dma_free(void *memory, size_t size) { (void)memory, (void)size; }

static size_t test_dma_address(const void *memory, uint64_t *address) {
  const uint8_t *at = memory;
  if (at < test_dma || at >= test_dma + TEST_DMA_SIZE) {
    return 0;
  }
  *address = TEST_DMA_BUS + (uint64_t)(at - test_dma);
  return (size_t)(test_dma + TEST_DMA_SIZE - at);
}

static const struct bsd_host_dma test_dma_allocator = {
    test_dma_allocate,
    test_dma_free,
    test_dma_address,
};

static uint64_t bus_of(const void *memory) {
  return TEST_DMA_BUS + (uint64_t)((const uint8_t *)memory - test_dma);
}

static void check_bus_dma(void) {
  bsd_host_set_dma(&test_dma_allocator);
  test_dma_used = 0;

  bus_dma_segment_t segment;
  int segments = 0;
  caddr_t memory = NULL;
  CHECK(bus_dmamem_alloc(&bsd_bus_dma_tag, 8192, PAGE_SIZE, 0, &segment, 1, &segments,
                         BUS_DMA_NOWAIT) == 0);
  CHECK(segments == 1 && segment.ds_len == 8192 && (segment.ds_addr & PAGE_MASK) == 0);
  CHECK(bus_dmamem_map(&bsd_bus_dma_tag, &segment, 1, 8192, &memory, BUS_DMA_NOWAIT) == 0);
  CHECK(memory != NULL && bus_of(memory) == segment.ds_addr);

  /* Segments split at the map's segment size... */
  bus_dmamap_t map;
  CHECK(bus_dmamap_create(&bsd_bus_dma_tag, 8192, 4, 1024, 0, BUS_DMA_NOWAIT, &map) == 0);
  CHECK(bus_dmamap_load(&bsd_bus_dma_tag, map, memory, 3000, NULL, BUS_DMA_NOWAIT) == 0);
  CHECK(map->dm_nsegs == 3 && map->dm_mapsize == 3000);
  CHECK(map->dm_segs[0].ds_addr == segment.ds_addr && map->dm_segs[0].ds_len == 1024);
  CHECK(map->dm_segs[1].ds_addr == segment.ds_addr + 1024 && map->dm_segs[1].ds_len == 1024);
  CHECK(map->dm_segs[2].ds_addr == segment.ds_addr + 2048 && map->dm_segs[2].ds_len == 952);

  /* ...and are refused when there are too many. */
  CHECK(bus_dmamap_load(&bsd_bus_dma_tag, map, memory, 5000, NULL, BUS_DMA_NOWAIT) == EFBIG);
  CHECK(map->dm_nsegs == 0);
  bus_dmamap_destroy(&bsd_bus_dma_tag, map);

  /* A boundary splits a segment that would cross it. */
  CHECK(bus_dmamap_create(&bsd_bus_dma_tag, 8192, 2, 8192, 4096, BUS_DMA_NOWAIT, &map) == 0);
  CHECK(bus_dmamap_load(&bsd_bus_dma_tag, map, memory + 3000, 2000, NULL, BUS_DMA_NOWAIT) == 0);
  CHECK(map->dm_nsegs == 2 && map->dm_segs[0].ds_len == 1096 && map->dm_segs[1].ds_len == 904);
  CHECK(map->dm_segs[1].ds_addr == segment.ds_addr + 4096);

  /* Memory that is not the device's cannot be loaded. */
  uint8_t elsewhere[64];
  CHECK(bus_dmamap_load(&bsd_bus_dma_tag, map, elsewhere, sizeof(elsewhere), NULL,
                        BUS_DMA_NOWAIT) == EINVAL);
  bus_dmamap_destroy(&bsd_bus_dma_tag, map);
  bus_dmamem_free(&bsd_bus_dma_tag, &segment, 1);

  /* mbufs and their clusters are device memory, so a chain loads one segment per mbuf. */
  struct mbuf *m = m_gethdr(M_DONTWAIT, MT_DATA);
  struct mbuf *cluster = m_get(M_DONTWAIT, MT_DATA);
  CHECK(m != NULL && cluster != NULL);
  if (m != NULL && cluster != NULL) {
    MCLGET(cluster, M_DONTWAIT);
    CHECK(cluster->m_flags & M_EXT);
    m->m_len = 100;
    cluster->m_len = 1500;
    m->m_next = cluster;
    m->m_pkthdr.len = 1600;
    CHECK(bus_dmamap_create(&bsd_bus_dma_tag, MCLBYTES, 4, MCLBYTES, 0, BUS_DMA_NOWAIT, &map) == 0);
    CHECK(bus_dmamap_load_mbuf(&bsd_bus_dma_tag, map, m, BUS_DMA_NOWAIT) == 0);
    CHECK(map->dm_nsegs == 2 && map->dm_mapsize == 1600);
    CHECK(map->dm_segs[0].ds_addr == bus_of(mtod(m, void *)) && map->dm_segs[0].ds_len == 100);
    CHECK(map->dm_segs[1].ds_addr == bus_of(mtod(cluster, void *)) &&
          map->dm_segs[1].ds_len == 1500);
    bus_dmamap_unload(&bsd_bus_dma_tag, map);
    CHECK(map->dm_nsegs == 0);
    bus_dmamap_destroy(&bsd_bus_dma_tag, map);
  }
  m_freem(m);

  bsd_host_set_dma(NULL);
}

/*
 * A PCI function in configuration space alone: an Intel 9260 with power management and PCI Express
 * capabilities, and one 64-bit memory window.
 */
static uint32_t test_configuration[1024];
static uint8_t test_window[0x100];

struct test_softc {
  struct device dev;
  struct ifnet interface;
  int express;
  int msix;
  int msi;
  bus_space_handle_t registers;
  bus_size_t size;
  int hooked;
  int hooked_during_attach;
  int interrupts;
};

static const struct pci_matchid test_ids[] = {
    {PCI_VENDOR_INTEL, PCI_PRODUCT_INTEL_WL_9260_1},
};

static int test_match(struct device *parent, void *match, void *aux) {
  (void)parent, (void)match;
  return pci_matchbyid(aux, test_ids, nitems(test_ids));
}

static int test_interrupt(void *argument) {
  struct test_softc *sc = argument;
  ++sc->interrupts;
  return 1;
}

static void test_hook(struct device *self) { ((struct test_softc *)self)->hooked = 1; }

static void test_attach(struct device *parent, struct device *self, void *aux) {
  (void)parent;
  struct test_softc *sc = (struct test_softc *)self;
  struct pci_attach_args *pa = aux;
  int offset = 0;
  sc->express =
      pci_get_capability(pa->pa_pc, pa->pa_tag, PCI_CAP_PCIEXPRESS, &offset, NULL) ? offset : -1;
  CHECK(!pci_get_capability(pa->pa_pc, pa->pa_tag, PCI_CAP_MSI, NULL, NULL));

  pcireg_t type = pci_mapreg_type(pa->pa_pc, pa->pa_tag, PCI_MAPREG_START);
  CHECK(type == (PCI_MAPREG_TYPE_MEM | PCI_MAPREG_MEM_TYPE_64BIT));
  CHECK(pci_mapreg_map(pa, PCI_MAPREG_START, type, 0, NULL, &sc->registers, NULL, &sc->size, 0) ==
        0);
  CHECK(pci_mapreg_map(pa, PCI_MAPREG_START + 8, type, 0, NULL, &sc->registers, NULL, NULL, 0) ==
        EINVAL);

  pci_intr_handle_t ih;
  sc->msix = pci_intr_map_msix(pa, 0, &ih) == 0;
  sc->msi = pci_intr_map_msi(pa, &ih) == 0;
  CHECK(pci_intr_establish(pa->pa_pc, ih, IPL_NET, test_interrupt, sc, self->dv_xname) != NULL);

  config_mountroot(self, test_hook);
  sc->hooked_during_attach = sc->hooked;

  strlcpy(sc->interface.if_xname, self->dv_xname, IFNAMSIZ);
  if_attach(&sc->interface);
}

static const struct cfattach test_ca = {sizeof(struct test_softc), test_match, test_attach, NULL,
                                        NULL};

static void check_pci(void) {
  memset(test_configuration, 0, sizeof(test_configuration));
  test_configuration[PCI_ID_REG / 4] = PCI_VENDOR_INTEL | (PCI_PRODUCT_INTEL_WL_9260_1 << 16);
  test_configuration[PCI_COMMAND_STATUS_REG / 4] = PCI_STATUS_CAPLIST_SUPPORT;
  test_configuration[PCI_CAPLISTPTR_REG / 4] = 0x40;
  test_configuration[0x40 / 4] = PCI_CAP_PWRMGMT | (0x50 << 8);
  test_configuration[0x50 / 4] = PCI_CAP_PCIEXPRESS;
  test_configuration[PCI_MAPREG_START / 4] = PCI_MAPREG_TYPE_MEM | PCI_MAPREG_MEM_TYPE_64BIT;

  struct bsd_pci pci;
  memset(&pci, 0, sizeof(pci));
  pci.configuration = test_configuration;
  pci.windows[0] = test_window;
  pci.window_sizes[0] = sizeof(test_window);
  pci.interrupt = BSD_PCI_MSIX;

  struct device *device = NULL;
  struct ifnet *ifp = bsd_pci_attach(&pci, &test_ca, "test0", &device);
  struct test_softc *sc = (struct test_softc *)device;
  CHECK(sc != NULL && ifp == &sc->interface);
  if (sc != NULL) {
    CHECK(strcmp(sc->dev.dv_xname, "test0") == 0);
    CHECK(sc->express == 0x50);
    CHECK(sc->registers == (bus_space_handle_t)test_window && sc->size == sizeof(test_window));
    CHECK(sc->msix && !sc->msi);
    /* The hook runs once attaching is over, not inside it. */
    CHECK(sc->hooked && !sc->hooked_during_attach);
    CHECK(bsd_pci_interrupt(&pci) == 1 && sc->interrupts == 1);
    pci_conf_write(&pci, 0, 0x44, 0x1234);
    CHECK(test_configuration[0x44 / 4] == 0x1234);
    if_detach(&sc->interface);
    free(sc, M_DEVBUF, sizeof(*sc));
  }

  /* Another device is not matched, and nothing is allocated for it. */
  test_configuration[PCI_ID_REG / 4] = PCI_VENDOR_INTEL | (PCI_PRODUCT_INTEL_WL_8265_1 << 16);
  memset(&pci, 0, sizeof(pci));
  pci.configuration = test_configuration;
  CHECK(bsd_pci_attach(&pci, &test_ca, "test1", &device) == NULL && device == NULL);
}

int bsd_layer_test(void) {
  failures = 0;
  bsd_host_lock();
  check_timeouts();
  check_tasks();
  check_sleep();
  check_delay();
  check_rwlock();
  check_mbufs();
  check_crypto();
  check_ccmp();
  check_attach();
  check_he();
  check_bus_dma();
  check_pci();
  bsd_host_unlock();
  return failures;
}
