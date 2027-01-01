/*
 * The parts of OpenBSD's struct ifnet net80211 and its drivers use, and the interface functions
 * they call. There is no routing or protocol layer: if_input hands decapsulated Ethernet frames to
 * the program through the interface's input hook, and the program queues frames for transmission
 * with if_enqueue. See drivers/wireless.md.
 */
#ifndef _NET_IF_VAR_H_
#define _NET_IF_VAR_H_

#include <net/if.h>
#include <sys/mbuf.h>
#include <sys/queue.h>
#include <sys/refcnt.h>
#include <sys/task.h>
#include <sys/time.h>

struct rtentry;
struct netstack;
struct ifnet;
struct ifmedia;

struct ifqueue {
  struct ifnet *ifq_if;
  struct mbuf_list ifq_ml;
  unsigned int ifq_maxlen;
  unsigned int ifq_oactive;
  uint64_t ifq_qdrops;
  uint64_t ifq_packets;
  uint64_t ifq_bytes;

  /* What this layer adds: ifq_dequeue calls if_room once the queue is down to this many frames, if
   * ifq_room_wanted is set, which it clears. */
  unsigned int ifq_room_below;
  unsigned int ifq_room_wanted;
};

#define IFQ_MAXLEN 256

/* Received frames go up as they arrive, so a receive queue is only whose it is. */
struct ifiqueue {
  struct ifnet *ifiq_if;
};

TAILQ_HEAD(ifnet_head, ifnet);
extern struct ifnet_head ifnetlist;

struct ifnet {
  TAILQ_ENTRY(ifnet) if_list;
  void *if_softc;
  char if_xname[IFNAMSIZ];
  unsigned int if_index;
  struct refcnt if_refcnt;
  int if_pcount;
  caddr_t if_bpf;
  caddr_t if_bridgeidx;
  caddr_t if_switchport;
  caddr_t if_mcast;
  caddr_t if_mcast6;
  int if_timer;
  unsigned short if_flags;
  int if_xflags;
  struct if_data if_data;
  uint32_t if_hardmtu;
  unsigned short if_rtlabelid;
  uint8_t if_priority;
  uint8_t if_llprio;
  int if_capabilities;
  int if_hdrlen;
  struct ifqueue if_snd;
  struct ifiqueue if_rcv;
  struct sockaddr_dl *if_sadl;

  int (*if_output)(struct ifnet *, struct mbuf *, struct sockaddr *, struct rtentry *);
  void (*if_start)(struct ifnet *);
  int (*if_ioctl)(struct ifnet *, u_long, caddr_t);
  void (*if_watchdog)(struct ifnet *);
  int (*if_wol)(struct ifnet *, int);

  /* What this layer adds: where if_input delivers each frame, which then belongs to the callee. */
  void (*if_deliver)(void *, struct mbuf *);
  void *if_deliver_arg;

  /* Called when the send queue has room again for a program that found it full; see ifqueue. */
  void (*if_room)(void *);
  void *if_room_arg;

  /* Called by if_link_state_change after the state changes. */
  void (*if_link_hook)(void *);
  void *if_link_hook_arg;

  struct timeval if_watchdog_due;
};

#define if_mtu if_data.ifi_mtu
#define if_type if_data.ifi_type
#define if_addrlen if_data.ifi_addrlen
#define if_hdrlen_data if_data.ifi_hdrlen
#define if_link_state if_data.ifi_link_state
#define if_baudrate if_data.ifi_baudrate
#define if_ipackets if_data.ifi_ipackets
#define if_ierrors if_data.ifi_ierrors
#define if_opackets if_data.ifi_opackets
#define if_oerrors if_data.ifi_oerrors
#define if_collisions if_data.ifi_collisions
#define if_ibytes if_data.ifi_ibytes
#define if_obytes if_data.ifi_obytes
#define if_imcasts if_data.ifi_imcasts
#define if_omcasts if_data.ifi_omcasts
#define if_iqdrops if_data.ifi_iqdrops
#define if_oqdrops if_data.ifi_oqdrops
#define if_noproto if_data.ifi_noproto
#define if_lastchange if_data.ifi_lastchange
#define if_capabilities_data if_data.ifi_capabilities

#define IF_WIRED_DEFAULT_PRIORITY 0
#define IF_WIRELESS_DEFAULT_PRIORITY 4

void ifq_init(struct ifqueue *, struct ifnet *);
int ifq_enqueue(struct ifqueue *, struct mbuf *);
struct mbuf *ifq_dequeue(struct ifqueue *);
unsigned int ifq_purge(struct ifqueue *);
void ifq_set_maxlen(struct ifqueue *, unsigned int);
#define ifq_len(ifq) ml_len(&(ifq)->ifq_ml)
#define ifq_empty(ifq) (ifq_len(ifq) == 0)
#define ifq_is_oactive(ifq) ((ifq)->ifq_oactive)
#define ifq_set_oactive(ifq) ((ifq)->ifq_oactive = 1)
#define ifq_clr_oactive(ifq) ((ifq)->ifq_oactive = 0)
void ifq_restart(struct ifqueue *);

/* Gives the frames to the interface. Zero, for none were dropped. */
int ifiq_input(struct ifiqueue *, struct mbuf_list *);

/* How many buffers a driver may have in a receive ring. OpenBSD lowers it while frames arrive
 * faster than they are taken; here it stays at the most the driver asked for. */
void if_rxr_init(struct if_rxring *, unsigned int, unsigned int);
unsigned int if_rxr_get(struct if_rxring *, unsigned int);
#define if_rxr_put(ring, count) ((ring)->rxr_alive -= (count))
#define if_rxr_livelocked(ring) ((void)(ring))

int if_enqueue(struct ifnet *, struct mbuf *);
void if_start(struct ifnet *);
void if_input(struct ifnet *, struct mbuf_list *);
void if_vinput(struct ifnet *, struct mbuf *, struct netstack *);
int if_output_ml(struct ifnet *, struct mbuf_list *, struct sockaddr *, struct rtentry *);

#endif
