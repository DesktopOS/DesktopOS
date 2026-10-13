/*
 * Keeping the firmware on the access point's channel once iwm has associated.
 *
 * iwm protects a join with a time event, which holds the firmware on the channel, of two beacon
 * intervals from the start of authentication. Once associated, the firmware is expected to stay on
 * the channel by following the access point's beacons. Joins on the laptop sometimes reach RUN and
 * then hear nothing more, not even beacons, and never send the handshake's reply, until iwm's
 * transmit watchdog restarts the hardware 15 seconds later. The working explanation is a time
 * event that ended before the firmware had a beacon to follow; Linux's iwlwifi likewise protects
 * the session again after association when no beacon has been heard yet. Each association logs
 * whether its time event had ended, to check that explanation.
 *
 * This goes between iwm and net80211's state machine, which iwm calls once it has done its part of
 * each change, and as iwm hands over RUN, protects the session for another ten beacon intervals.
 * See drivers/wireless.md.
 */
#include "softc.h"
#include "session.h"

#define IWM_SESSION_AFTER_ASSOC_INTERVALS 10

/* net80211's ieee80211_newstate, which iwm calls from its state task. */
static int (*iwm_newstate_original)(struct ieee80211com *, enum ieee80211_state, int);

/* When the last authentication began, in host uptime. */
static uint64_t iwm_auth_started;

static int iwm_newstate_protecting(struct ieee80211com *ic, enum ieee80211_state nstate, int arg) {
  struct iwm_softc *sc = ic->ic_if.if_softc;
  struct iwm_node *in = (struct iwm_node *)ic->ic_bss;

  if (ic->ic_opmode == IEEE80211_M_STA && in != NULL &&
      (sc->sc_flags & (IWM_FLAG_STA_ACTIVE | IWM_FLAG_SHUTDOWN)) == IWM_FLAG_STA_ACTIVE) {
    if (nstate == IEEE80211_S_AUTH) {
      iwm_auth_started = nsecuptime();
    } else if (nstate == IEEE80211_S_RUN && ic->ic_state == IEEE80211_S_ASSOC) {
      uint32_t interval = in->in_ni.ni_intval;
      printf("%s: associated %llu ms after authentication began, %s\n", DEVNAME(sc),
             (unsigned long long)((nsecuptime() - iwm_auth_started) / 1000000),
             (sc->sc_flags & IWM_FLAG_TE_ACTIVE) ? "within the time event"
                                                 : "after the time event ended");
      iwm_unprotect_session(sc, in);
      iwm_protect_session(
          sc, in, interval ? interval * IWM_SESSION_AFTER_ASSOC_INTERVALS : IEEE80211_DUR_TU,
          interval / 2);
    }
  }
  return iwm_newstate_original(ic, nstate, arg);
}

void iwm_protect_association(struct device *self) {
  struct iwm_softc *sc = (struct iwm_softc *)self;
  if (sc->sc_newstate != iwm_newstate_protecting) {
    iwm_newstate_original = sc->sc_newstate;
    sc->sc_newstate = iwm_newstate_protecting;
  }
}
