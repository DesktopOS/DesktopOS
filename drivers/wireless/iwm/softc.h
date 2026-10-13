/*
 * iwm's softc, as the C files beside iwm.cpp reach into it: OpenBSD's headers in the order
 * if_iwm.c includes them, what if_iwm.c defines before its own, and the functions of if_iwm.c
 * these call, which it declares only for itself.
 */
#ifndef DESKTOP_IWM_SOFTC_H
#define DESKTOP_IWM_SOFTC_H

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

#define le16_to_cpup(_a_) (le16toh(*(const uint16_t *)(_a_)))
#define le32_to_cpup(_a_) (le32toh(*(const uint32_t *)(_a_)))

#include <dev/pci/if_iwmreg.h>
#include <dev/pci/if_iwmvar.h>

#define DEVNAME(_s) ((_s)->sc_dev.dv_xname)

int iwm_nic_lock(struct iwm_softc *);
void iwm_nic_unlock(struct iwm_softc *);
uint32_t iwm_read_prph(struct iwm_softc *, uint32_t);
void iwm_nic_error(struct iwm_softc *);
void iwm_protect_session(struct iwm_softc *, struct iwm_node *, uint32_t, uint32_t);
void iwm_unprotect_session(struct iwm_softc *, struct iwm_node *);

#endif
