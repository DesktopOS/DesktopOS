/*
 * Saving power with the access point, as Linux's iwlwifi does by default.
 *
 * iwm tells the firmware only that it may turn the radio off (POWER_SAVE_ENA), never that the
 * station saves power with its access point (POWER_MANAGEMENT_ENA), so the receiver stays on
 * between beacons. It also leaves beacon filtering off, so every beacon from the access point,
 * about ten a second, reaches the host. OpenBSD's reason is that net80211 learns ERP and HT
 * protection changes from beacons; the firmware's filter passes a beacon whose elements changed,
 * which is what Linux's mac80211 relies on for the same changes, as well as one whose signal
 * moved by 5 dB and one in every 50 regardless.
 *
 * Once the link is up, which with WPA is once the handshake has made the port valid, as Linux
 * waits for the station to be authorized, this turns beacon filtering on, then sends the MAC
 * power command again with power management on and Linux's 100 ms receive and transmit data
 * timeouts, and turns beacon abort on with it, as iwm_power_mac_update_mode does. Each change of
 * state takes the link down first, and iwm_run sends its own command on the way back to RUN, so
 * each association starts from iwm's settings and gets these once its link is up again.
 */
#include "softc.h"
#include "power.h"

/* Linux's IWL_MVM_DEFAULT_PS_RX_DATA_TIMEOUT and IWL_MVM_DEFAULT_PS_TX_DATA_TIMEOUT, in µs. */
#define IWM_POWER_DATA_TIMEOUT_USEC (100 * 1000)

static struct iwm_softc *iwm_power_softc;
static int iwm_power_save;
static int iwm_power_filter;
static int iwm_power_link_up;
static struct task iwm_power_task_handle;

/* The wireless layer's hook, which this goes in front of. */
static void (*iwm_power_link_original)(void *);
static void *iwm_power_link_original_arg;

static void iwm_power_apply(struct iwm_softc *sc) {
  struct ieee80211com *ic = &sc->sc_ic;
  struct ifnet *ifp = &ic->ic_if;
  struct iwm_node *in = (struct iwm_node *)ic->ic_bss;
  struct iwm_mac_power_cmd cmd;
  int err;

  if (ic->ic_state != IEEE80211_S_RUN || !LINK_STATE_IS_UP(ifp->if_link_state) || in == NULL ||
      (sc->sc_flags & IWM_FLAG_STA_ACTIVE) == 0) {
    return;
  }

  if (iwm_power_filter) {
    err = iwm_enable_beacon_filter(sc, in);
    if (err) {
      printf("%s: could not filter beacons (error %d)\n", DEVNAME(sc), err);
    }
  }

  if (iwm_power_save) {
    memset(&cmd, 0, sizeof(cmd));
    iwm_power_build_cmd(sc, in, &cmd);
    cmd.flags |= htole16(IWM_POWER_FLAGS_POWER_MANAGEMENT_ENA_MSK);
    cmd.rx_data_timeout = htole32(IWM_POWER_DATA_TIMEOUT_USEC);
    cmd.tx_data_timeout = htole32(IWM_POWER_DATA_TIMEOUT_USEC);
    err = iwm_send_cmd_pdu(sc, IWM_MAC_PM_POWER_TABLE, 0, sizeof(cmd), &cmd);
    if (err) {
      printf("%s: could not save power with the access point (error %d)\n", DEVNAME(sc), err);
      return;
    }
    /* Does nothing unless beacons are filtered. */
    err = iwm_update_beacon_abort(sc, in, 1);
    if (err) {
      printf("%s: could not abort unchanged beacons (error %d)\n", DEVNAME(sc), err);
    }
  }

  const char *filtering = !sc->sc_bf.bf_enabled  ? ""
                          : sc->sc_bf.ba_enabled ? " beacon filtering and abort"
                                                 : " beacon filtering";
  printf("%s: saving power with %s:%s%s%s\n", DEVNAME(sc), ether_sprintf(in->in_ni.ni_bssid),
         iwm_power_save ? " power management" : "",
         (iwm_power_save && *filtering != '\0') ? "," : "", filtering);
}

static void iwm_power_task(void *arg) {
  struct iwm_softc *sc = arg;
  int s = splnet();
  if ((sc->sc_flags & IWM_FLAG_SHUTDOWN) == 0) {
    iwm_power_apply(sc);
  }
  refcnt_rele_wake(&sc->task_refs);
  splx(s);
}

/*
 * net80211 takes the link down on every change of state, and up once a station in RUN may pass
 * traffic, either here or from a task, so the commands wait for a task of their own.
 */
static void iwm_power_link_changed(void *arg) {
  struct iwm_softc *sc = iwm_power_softc;
  struct ifnet *ifp = &sc->sc_ic.ic_if;
  int up = LINK_STATE_IS_UP(ifp->if_link_state) && sc->sc_ic.ic_state == IEEE80211_S_RUN &&
           sc->sc_ic.ic_opmode == IEEE80211_M_STA;

  if (iwm_power_link_original != NULL) {
    iwm_power_link_original(iwm_power_link_original_arg);
  }
  (void)arg;
  if (up && !iwm_power_link_up) {
    iwm_add_task(sc, systq, &iwm_power_task_handle);
  }
  iwm_power_link_up = up;
}

void iwm_save_power(struct device *self, int power_save, int filter_beacons) {
  struct iwm_softc *sc = (struct iwm_softc *)self;
  struct ifnet *ifp = &sc->sc_ic.ic_if;

  if ((!power_save && !filter_beacons) || ifp->if_link_hook == iwm_power_link_changed) {
    return;
  }
  iwm_power_softc = sc;
  iwm_power_save = power_save;
  iwm_power_filter = filter_beacons;
  task_set(&iwm_power_task_handle, iwm_power_task, sc);
  iwm_power_link_original = ifp->if_link_hook;
  iwm_power_link_original_arg = ifp->if_link_hook_arg;
  ifp->if_link_hook = iwm_power_link_changed;
  ifp->if_link_hook_arg = sc;
}
