/*
 * What iwm.cpp needs to know of iwm's softc, which only OpenBSD's headers describe: whether the
 * platform's radio kill switch holds the radio off. iwm records it in sc_flags whenever its
 * interrupt or a hardware start or stop reads the switch.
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

#include "killswitch.h"

int iwm_radio_killed(struct device *self) {
  return (((struct iwm_softc *)self)->sc_flags & IWM_FLAG_RFKILL) != 0;
}
