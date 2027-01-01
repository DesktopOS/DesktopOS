/*
 * The interface layer net80211 and its drivers sit on: interface attachment, the send queue, and
 * the Ethernet entry points. There is no protocol stack above. Received frames go to the program
 * through if_deliver, and the program sends Ethernet frames through bsd_if_transmit, which enters
 * net80211 where OpenBSD's Ethernet output would. See drivers/wireless.md.
 */
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/mbuf.h>
#include <sys/socket.h>
#include <sys/sockio.h>
#include <sys/timeout.h>

#include <net/if.h>
#include <net/if_media.h>
#include <net/if_types.h>
#include <net/if_var.h>
#include <net/route.h>
#include <netinet/in.h>
#include <netinet/if_ether.h>

#include "bsd.h"

struct ifnet_head ifnetlist = TAILQ_HEAD_INITIALIZER(ifnetlist);
static unsigned int if_next_index = 1;

u_int8_t etherbroadcastaddr[ETHER_ADDR_LEN] = {0xff, 0xff, 0xff, 0xff, 0xff, 0xff};
u_int8_t etheranyaddr[ETHER_ADDR_LEN] = {0, 0, 0, 0, 0, 0};

void ifq_init(struct ifqueue *ifq, struct ifnet *ifp) {
  memset(ifq, 0, sizeof(*ifq));
  ifq->ifq_if = ifp;
  ml_init(&ifq->ifq_ml);
  ifq->ifq_maxlen = IFQ_MAXLEN;
}

int ifq_enqueue(struct ifqueue *ifq, struct mbuf *m) {
  if (ml_len(&ifq->ifq_ml) >= ifq->ifq_maxlen) {
    ++ifq->ifq_qdrops;
    m_freem(m);
    return ENOBUFS;
  }
  ++ifq->ifq_packets;
  ifq->ifq_bytes += m->m_pkthdr.len;
  ml_enqueue(&ifq->ifq_ml, m);
  return 0;
}

struct mbuf *ifq_dequeue(struct ifqueue *ifq) {
  struct mbuf *m = ml_dequeue(&ifq->ifq_ml);
  if (ifq->ifq_room_wanted && ml_len(&ifq->ifq_ml) <= ifq->ifq_room_below) {
    ifq->ifq_room_wanted = 0;
    if (ifq->ifq_if->if_room != NULL) {
      ifq->ifq_if->if_room(ifq->ifq_if->if_room_arg);
    }
  }
  return m;
}

unsigned int ifq_purge(struct ifqueue *ifq) { return ml_purge(&ifq->ifq_ml); }

void ifq_set_maxlen(struct ifqueue *ifq, unsigned int length) { ifq->ifq_maxlen = length; }

void ifq_restart(struct ifqueue *ifq) {
  ifq_clr_oactive(ifq);
  if_start(ifq->ifq_if);
}

void if_attach(struct ifnet *ifp) {
  ifq_init(&ifp->if_snd, ifp);
  ifp->if_rcv.ifiq_if = ifp;
  refcnt_init(&ifp->if_refcnt);
  ifp->if_index = if_next_index++;
  TAILQ_INSERT_TAIL(&ifnetlist, ifp, if_list);
}

void if_attachhead(struct ifnet *ifp) { if_attach(ifp); }

void if_deactivate(struct ifnet *ifp) {
  ifq_purge(&ifp->if_snd);
  ifp->if_deliver = NULL;
}

void if_detach(struct ifnet *ifp) {
  if_deactivate(ifp);
  TAILQ_REMOVE(&ifnetlist, ifp, if_list);
}

int if_addgroup(struct ifnet *ifp, const char *group) {
  (void)ifp;
  (void)group;
  return 0;
}

int if_setlladdr(struct ifnet *ifp, const uint8_t *address) {
  memcpy(((struct arpcom *)ifp)->ac_enaddr, address, ETHER_ADDR_LEN);
  return 0;
}

void if_link_state_change(struct ifnet *ifp) {
  if (ifp->if_link_hook != NULL) {
    ifp->if_link_hook(ifp->if_link_hook_arg);
  }
}

void rtm_80211info(struct ifnet *ifp, struct if_ieee80211_data *ifie) {
  (void)ifie;
  if_link_state_change(ifp);
}

void if_start(struct ifnet *ifp) {
  if (ifp->if_start != NULL) {
    ifp->if_start(ifp);
  }
}

int if_enqueue(struct ifnet *ifp, struct mbuf *m) {
  int error = ifq_enqueue(&ifp->if_snd, m);
  if (error != 0) {
    ++ifp->if_oerrors;
    return error;
  }
  if_start(ifp);
  return 0;
}

void if_input(struct ifnet *ifp, struct mbuf_list *ml) {
  struct mbuf *m;
  while ((m = ml_dequeue(ml)) != NULL) {
    ++ifp->if_ipackets;
    ifp->if_ibytes += m->m_pkthdr.len;
    if (ifp->if_deliver != NULL) {
      ifp->if_deliver(ifp->if_deliver_arg, m);
    } else {
      m_freem(m);
    }
  }
}

int ifiq_input(struct ifiqueue *ifiq, struct mbuf_list *ml) {
  if_input(ifiq->ifiq_if, ml);
  return 0;
}

void if_rxr_init(struct if_rxring *ring, unsigned int low, unsigned int high) {
  memset(ring, 0, sizeof(*ring));
  ring->rxr_lwm = low;
  ring->rxr_hwm = high;
  ring->rxr_cwm = high;
}

unsigned int if_rxr_get(struct if_rxring *ring, unsigned int wanted) {
  unsigned int free = ring->rxr_cwm - ring->rxr_alive;
  unsigned int given = wanted < free ? wanted : free;
  ring->rxr_alive += given;
  return given;
}

void if_vinput(struct ifnet *ifp, struct mbuf *m, struct netstack *ns) {
  (void)ns;
  struct mbuf_list ml = MBUF_LIST_INITIALIZER();
  ml_enqueue(&ml, m);
  if_input(ifp, &ml);
}

void ether_ifattach(struct ifnet *ifp) {
  struct arpcom *ac = (struct arpcom *)ifp;
  ifp->if_type = IFT_ETHER;
  ifp->if_addrlen = ETHER_ADDR_LEN;
  ifp->if_hdrlen = ETHER_HDR_LEN;
  if (ifp->if_mtu == 0) {
    ifp->if_mtu = ETHERMTU;
  }
  if (ifp->if_hardmtu == 0) {
    ifp->if_hardmtu = ETHERMTU;
  }
  if (ifp->if_output == NULL) {
    ifp->if_output = ether_output;
  }
  LIST_INIT(&ac->ac_multiaddrs);
}

void ether_ifdetach(struct ifnet *ifp) { if_deactivate(ifp); }

/*
 * OpenBSD's Ethernet output builds the header from a destination socket address. Frames here
 * arrive from the program with their header already written, so this only queues them.
 */
int ether_output(struct ifnet *ifp, struct mbuf *m, struct sockaddr *destination,
                 struct rtentry *route) {
  (void)destination;
  (void)route;
  if (m->m_pkthdr.len < ETHER_HDR_LEN) {
    m_freem(m);
    return EINVAL;
  }
  return if_enqueue(ifp, m);
}

/* Every multicast frame is passed up; the network service filters. */
int ether_addmulti(struct ifreq *ifr, struct arpcom *ac) {
  (void)ifr;
  (void)ac;
  return 0;
}

int ether_delmulti(struct ifreq *ifr, struct arpcom *ac) {
  (void)ifr;
  (void)ac;
  return 0;
}

int ether_ioctl(struct ifnet *ifp, struct arpcom *ac, u_long command, caddr_t data) {
  (void)ac;
  struct ifreq *ifr = (struct ifreq *)data;
  switch (command) {
  case SIOCSIFMTU:
    if (ifr->ifr_mtu < ETHERMIN || ifr->ifr_mtu > (int)ifp->if_hardmtu) {
      return EINVAL;
    }
    ifp->if_mtu = ifr->ifr_mtu;
    return 0;
  default:
    return ENOTTY;
  }
}

char *ether_sprintf(u_char *address) {
  static const char digits[] = "0123456789abcdef";
  static char text[4][ETHER_ADDR_LEN * 3];
  static unsigned int next;
  char *out = text[next++ % 4];
  for (int i = 0; i < ETHER_ADDR_LEN; ++i) {
    out[i * 3] = digits[address[i] >> 4];
    out[i * 3 + 1] = digits[address[i] & 15];
    out[i * 3 + 2] = i + 1 < ETHER_ADDR_LEN ? ':' : '\0';
  }
  return out;
}

u_int32_t ether_crc32_le_update(u_int32_t crc, const u_int8_t *buffer, size_t length) {
  for (size_t i = 0; i < length; ++i) {
    crc ^= buffer[i];
    for (int bit = 0; bit < 8; ++bit) {
      crc = (crc >> 1) ^ ((crc & 1) ? 0xedb88320U : 0);
    }
  }
  return crc;
}

u_int32_t ether_crc32_be_update(u_int32_t crc, const u_int8_t *buffer, size_t length) {
  for (size_t i = 0; i < length; ++i) {
    for (int bit = 0; bit < 8; ++bit) {
      u_int32_t carry = ((crc >> 31) & 1) ^ ((buffer[i] >> bit) & 1);
      crc <<= 1;
      if (carry) {
        crc ^= 0x04c11db7U;
      }
    }
  }
  return crc;
}

u_int32_t ether_crc32_le(const u_int8_t *buffer, size_t length) {
  return ether_crc32_le_update(0xffffffffU, buffer, length);
}

u_int32_t ether_crc32_be(const u_int8_t *buffer, size_t length) {
  return ether_crc32_be_update(0xffffffffU, buffer, length);
}

/*
 * OpenBSD's if_slowtimo: once a second, each interface whose if_timer is running counts it down and
 * has its watchdog called when it reaches zero. net80211 times authentication and association out
 * this way.
 */
static struct timeout if_slowtimo_to;

static void if_slowtimo(void *argument) {
  (void)argument;
  struct ifnet *ifp;
  TAILQ_FOREACH(ifp, &ifnetlist, if_list) {
    if (ifp->if_timer > 0 && --ifp->if_timer == 0 && ifp->if_watchdog != NULL) {
      ifp->if_watchdog(ifp);
    }
  }
  timeout_add_sec(&if_slowtimo_to, 1);
}

void bsd_if_start_watchdogs(void) {
  timeout_set(&if_slowtimo_to, if_slowtimo, NULL);
  timeout_add_sec(&if_slowtimo_to, 1);
}

int bsd_if_transmit(struct ifnet *ifp, const void *frame, size_t length) {
  KERNEL_ASSERT_LOCKED();
  struct mbuf *m = m_devget((char *)frame, (int)length, 0);
  if (m == NULL) {
    ++ifp->if_oerrors;
    return ENOBUFS;
  }
  return ifp->if_output(ifp, m, NULL, NULL);
}

size_t bsd_mbuf_length(struct mbuf *m) { return (size_t)m->m_pkthdr.len; }

void bsd_mbuf_copy(struct mbuf *m, void *output) { m_copydata(m, 0, m->m_pkthdr.len, output); }

void bsd_mbuf_free(struct mbuf *m) { m_freem(m); }
