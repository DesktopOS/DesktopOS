/*
 * What iwm.cpp needs to know of iwm's softc, which only OpenBSD's headers describe: whether the
 * platform's radio kill switch holds the radio off. iwm records it in sc_flags whenever its
 * interrupt or a hardware start or stop reads the switch.
 */
#include "softc.h"
#include "killswitch.h"

int iwm_radio_killed(struct device *self) {
  return (((struct iwm_softc *)self)->sc_flags & IWM_FLAG_RFKILL) != 0;
}
