/*
 * Ends the scan iwm's firmware is running, so that net80211 chooses from what it has heard at once
 * (bsd_wlan_set_end_scan): the firmware answers the abort with the scan's completion, and
 * iwm_endscan has net80211 choose as at the end of any scan. A scan that finished meanwhile leaves
 * the abort nothing to do; LMAC firmware then refuses it, which changes nothing.
 */
#include "softc.h"
#include "scan.h"

int iwm_end_scan(struct ifnet *ifp) {
  struct iwm_softc *sc = ifp->if_softc;
  if (!(sc->sc_flags & IWM_FLAG_SCANNING) || (sc->sc_flags & IWM_FLAG_SHUTDOWN)) {
    return 0;
  }
  if (isset(sc->sc_enabled_capa, IWM_UCODE_TLV_CAPA_UMAC_SCAN)) {
    return iwm_umac_scan_abort(sc);
  }
  return iwm_lmac_scan_abort(sc);
}
