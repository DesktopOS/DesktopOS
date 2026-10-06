/*
 * Starting the layer, in the order OpenBSD's main() starts the same pieces.
 */
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/mbuf.h>

#include "bsd.h"
#include "host.h"

static int bsd_started;

int bsd_init(void) {
  bsd_host_lock();
  int error = 0;
  if (!bsd_started) {
    mbinit();
    mbcpuinit();
    if (bsd_timeout_start() != 0 || bsd_taskq_start() != 0) {
      error = -1;
    } else {
      bsd_if_start_watchdogs();
      bsd_started = 1;
    }
  }
  bsd_host_unlock();
  return error;
}
