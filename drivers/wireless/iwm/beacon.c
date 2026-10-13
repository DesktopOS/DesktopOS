/*
 * Giving iwm the access point's DTIM period before it associates.
 *
 * net80211 joins with a copy of the access point's scan entry, and a beacon heard after that
 * updates the entry, not the copy; the copy learns the DTIM period only from a beacon heard once
 * associated. A scan that heard only probe responses, which carry no DTIM, leaves the copy without
 * one. iwm then tells the firmware the station is not yet associated and waits for a beacon to
 * say otherwise. On the laptop, joining an access point on channel 161 that way, the firmware
 * heard nothing from the moment it reached RUN, beacons included, and never sent the handshake's
 * second message, whatever the channel width or power saving.
 *
 * So as iwm hands over ASSOC, before it asks to associate, a copy without a DTIM period takes the
 * scan entry's, with the beacon timestamp it counts from: the entry has usually heard a beacon by
 * then, during authentication if not before. Failing that it assumes a period of one, which the
 * first beacon heard once associated corrects through net80211's ic_updatedtim. Linux's mac80211
 * likewise waits for a beacon before associating. See drivers/wireless.md.
 */
#include "softc.h"
#include "beacon.h"

/* net80211's ieee80211_newstate, which iwm calls from its state task. */
static int (*iwm_newstate_original)(struct ieee80211com *, enum ieee80211_state, int);

static void iwm_take_beacon_timing(struct iwm_softc *sc, struct ieee80211_node *ni) {
  struct ieee80211com *ic = &sc->sc_ic;
  struct ieee80211_node *scanned = ieee80211_find_node(ic, ni->ni_macaddr);
  if (scanned != NULL && scanned != ni && scanned->ni_dtimperiod != 0) {
    ni->ni_dtimperiod = scanned->ni_dtimperiod;
    ni->ni_dtimcount = scanned->ni_dtimcount;
    ni->ni_rstamp = scanned->ni_rstamp;
    memcpy(ni->ni_tstamp, scanned->ni_tstamp, sizeof(ni->ni_tstamp));
    printf("%s: DTIM period %u from %s's last beacon\n", DEVNAME(sc), ni->ni_dtimperiod,
           ether_sprintf(ni->ni_bssid));
  } else {
    ni->ni_dtimperiod = 1;
    ni->ni_dtimcount = 0;
    printf("%s: no beacon heard from %s; assuming a DTIM period of 1\n", DEVNAME(sc),
           ether_sprintf(ni->ni_bssid));
  }
}

static int iwm_newstate_carrying(struct ieee80211com *ic, enum ieee80211_state nstate, int arg) {
  struct iwm_softc *sc = ic->ic_if.if_softc;
  struct ieee80211_node *ni = ic->ic_bss;
  if (nstate == IEEE80211_S_ASSOC && ic->ic_opmode == IEEE80211_M_STA && ni != NULL &&
      ni->ni_dtimperiod == 0) {
    iwm_take_beacon_timing(sc, ni);
  }
  return iwm_newstate_original(ic, nstate, arg);
}

void iwm_carry_beacon_timing(struct device *self) {
  struct iwm_softc *sc = (struct iwm_softc *)self;
  if (sc->sc_newstate != iwm_newstate_carrying) {
    iwm_newstate_original = sc->sc_newstate;
    sc->sc_newstate = iwm_newstate_carrying;
  }
}
