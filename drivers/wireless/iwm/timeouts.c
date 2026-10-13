/*
 * iwm reports a transmit queue whose frames the firmware never answered only as "device timeout",
 * and then restarts the hardware, which loses whatever would say why. This goes in front of the
 * interface's watchdog, which counts each queue's timer down once a second, and in the second a
 * timer is about to run out logs the state behind it first.
 */
#include <sys/param.h>
#include <sys/malloc.h>
#include <sys/mbuf.h>
#include <sys/rwlock.h>
#include <sys/socket.h>
#include <sys/sockio.h>
#include <sys/systm.h>
#include <sys/endian.h>

#include <sys/refcnt.h>
#include <sys/task.h>
#include <machine/bus.h>
#include <machine/intr.h>

#include <dev/pci/pcireg.h>
#include <dev/pci/pcivar.h>

#include <net/if.h>
#include <net/if_media.h>

#include <netinet/in.h>
#include <netinet/if_ether.h>

#include <net80211/ieee80211_var.h>
#include <net80211/ieee80211_amrr.h>
#include <net80211/ieee80211_ra.h>
#include <net80211/ieee80211_ra_vht.h>
#include <net80211/ieee80211_radiotap.h>

/* What if_iwm.c defines before its own headers, which use it. */
#define le16_to_cpup(_a_) (le16toh(*(const uint16_t *)(_a_)))
#define le32_to_cpup(_a_) (le32toh(*(const uint32_t *)(_a_)))

#include <dev/pci/if_iwmreg.h>
#include <dev/pci/if_iwmvar.h>

#include "timeouts.h"

/* As if_iwm.c names its device. */
#define DEVNAME(_s) ((_s)->sc_dev.dv_xname)

/* if_iwm.c's, declared there rather than in a header. */
int iwm_nic_lock(struct iwm_softc *);
void iwm_nic_unlock(struct iwm_softc *);
uint32_t iwm_read_prph(struct iwm_softc *, uint32_t);
void iwm_nic_error(struct iwm_softc *);

/* iwm_watchdog, which every iwm interface has. */
static void (*iwm_watchdog_original)(struct ifnet *);

/*
 * For each queue with frames outstanding, how far the driver has written and how far the
 * hardware's scheduler has read: a scheduler that read the frame leaves it with the firmware, one
 * that did not never started the queue. Then whether frames the hardware has received wait for an
 * interrupt that never ran the handler, the interrupt registers, and the firmware's error log,
 * which iwm_nic_error says is empty unless the firmware stopped on an error.
 */
static void iwm_report_timeout(struct iwm_softc *sc) {
  struct ieee80211com *ic = &sc->sc_ic;
  struct ieee80211_node *ni = ic->ic_bss;

  printf("%s: a transmit queue is about to time out: 802.11 state %s, flags 0x%x", DEVNAME(sc),
         ieee80211_state_name[ic->ic_state], sc->sc_flags);
  if (ni != NULL && ni->ni_chan != NULL && ni->ni_chan != IEEE80211_CHAN_ANYC) {
    printf(", access point %s on channel %u%s", ether_sprintf(ni->ni_bssid),
           ieee80211_chan2ieee(ic, ni->ni_chan),
           (ni->ni_chan->ic_flags & IEEE80211_CHAN_PASSIVE) ? " (passive)" : "");
  }
  printf("\n");

  int locked = iwm_nic_lock(sc);
  for (int i = 0; i < IWM_MAX_QUEUES; ++i) {
    struct iwm_tx_ring *ring = &sc->txq[i];
    if (ring->queued == 0 && sc->sc_tx_timer[i] == 0) {
      continue;
    }
    printf("%s:   queue %d: written to %d, %d queued, timer %d", DEVNAME(sc), ring->qid, ring->cur,
           ring->queued, sc->sc_tx_timer[i]);
    if (locked) {
      printf(", scheduler read to %u", iwm_read_prph(sc, IWM_SCD_QUEUE_RDPTR(ring->qid)) & 0xff);
    }
    printf("\n");
  }
  if (locked) {
    iwm_nic_unlock(sc);
  }

  int count = sc->sc_mqrx_supported ? IWM_RX_MQ_RING_COUNT : IWM_RX_RING_COUNT;
  printf("%s:   received: handled to %d, hardware closed to %d\n", DEVNAME(sc), sc->rxq.cur,
         (le16toh(sc->rxq.stat->closed_rb_num) & 0xfff) & (count - 1));
  if (sc->sc_msix) {
    printf("%s:   interrupts: fh 0x%08x mask 0x%08x, hw 0x%08x mask 0x%08x, automask 0x%x\n",
           DEVNAME(sc), IWM_READ(sc, IWM_CSR_MSIX_FH_INT_CAUSES_AD),
           IWM_READ(sc, IWM_CSR_MSIX_FH_INT_MASK_AD), IWM_READ(sc, IWM_CSR_MSIX_HW_INT_CAUSES_AD),
           IWM_READ(sc, IWM_CSR_MSIX_HW_INT_MASK_AD), IWM_READ(sc, IWM_CSR_MSIX_AUTOMASK_ST_AD));
  } else {
    printf("%s:   interrupts: 0x%08x mask 0x%08x, fh 0x%08x\n", DEVNAME(sc),
           IWM_READ(sc, IWM_CSR_INT), IWM_READ(sc, IWM_CSR_INT_MASK),
           IWM_READ(sc, IWM_CSR_FH_INT_STATUS));
  }
  iwm_nic_error(sc);
}

static void iwm_watchdog_reporting(struct ifnet *ifp) {
  struct iwm_softc *sc = ifp->if_softc;
  for (int i = 0; i < (int)nitems(sc->sc_tx_timer); ++i) {
    if (sc->sc_tx_timer[i] == 1) {
      iwm_report_timeout(sc);
      break;
    }
  }
  iwm_watchdog_original(ifp);
}

void iwm_watch_timeouts(struct device *self) {
  struct ifnet *ifp = &((struct iwm_softc *)self)->sc_ic.ic_if;
  if (ifp->if_watchdog != iwm_watchdog_reporting) {
    iwm_watchdog_original = ifp->if_watchdog;
    ifp->if_watchdog = iwm_watchdog_reporting;
  }
}
