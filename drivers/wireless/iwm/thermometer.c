/*
 * Has iwm's firmware measure the card's temperature, as Linux's iwl_mvm_get_temp does for firmware
 * that lists no version for the command: the firmware acknowledges the command and sends what it
 * measured in a notification, which if_iwm.c keeps in the softc (patch 0003).
 */
#include "softc.h"
#include "thermometer.h"

/*
 * The command, for firmware with IWM_UCODE_TLV_CAPA_EXTENDED_DTS_MEASURE and without, and what
 * Linux puts in it: DTS_DIRECT_WITHOUT_MEASURE, and DTS_TRIGGER_CMD_FLAGS_TEMP.
 */
struct iwm_ext_dts_measurement_cmd {
  uint32_t control_mode;
  uint32_t temperature;
  uint32_t sensor;
  uint32_t avg_factor;
  uint32_t bit_mode;
  uint32_t step_duration;
} __packed;

#define IWM_DTS_DIRECT_WITHOUT_MEASURE 3
#define IWM_DTS_TRIGGER_CMD_FLAGS_TEMP (1 << 0)

int iwm_measure_temperature(struct ifnet *ifp, int *celsius) {
  struct iwm_softc *sc = ifp->if_softc;
  uint32_t id = IWM_WIDE_ID(IWM_PHY_OPS_GROUP, IWM_CMD_DTS_MEASUREMENT_TRIGGER_WIDE);
  int generation = sc->sc_generation;
  int err;

  if ((ifp->if_flags & IFF_RUNNING) == 0 ||
      (sc->sc_flags & (IWM_FLAG_SHUTDOWN | IWM_FLAG_HW_ERR))) {
    return 0;
  }

  sc->sc_dts_measured = 0;
  if (isset(sc->sc_enabled_capa, IWM_UCODE_TLV_CAPA_EXTENDED_DTS_MEASURE)) {
    struct iwm_ext_dts_measurement_cmd cmd = {
        .control_mode = htole32(IWM_DTS_DIRECT_WITHOUT_MEASURE),
    };
    err = iwm_send_cmd_pdu(sc, id, 0, sizeof(cmd), &cmd);
  } else {
    uint32_t flags = htole32(IWM_DTS_TRIGGER_CMD_FLAGS_TEMP);
    err = iwm_send_cmd_pdu(sc, id, 0, sizeof(flags), &flags);
  }

  /* The notification may have come while the command waited for its acknowledgment. */
  while (!err && !sc->sc_dts_measured) {
    err = tsleep_nsec(&sc->sc_dts_measured, 0, "iwmdts", SEC_TO_NSEC(1));
  }
  if (err || generation != sc->sc_generation) {
    return -1;
  }

  *celsius = sc->sc_dts_celsius;
  return 1;
}
