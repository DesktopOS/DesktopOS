/*
 * The parts of OpenBSD's autoconfiguration, <sys/device.h>, a driver uses. There is no device
 * tree: the program attaches one driver to one device it already holds (bsd_pci_attach in bsd.h),
 * and the hooks a driver defers to config_mountroot run as soon as its attach function returns,
 * since the program's files are reachable from the start.
 */
#ifndef _SYS_DEVICE_H_
#define _SYS_DEVICE_H_

#include <sys/queue.h>
#include <sys/types.h>

enum devclass {
  DV_DULL,
  DV_CPU,
  DV_DISK,
  DV_IFNET,
  DV_TAPE,
  DV_TTY,
};

#define DVACT_DEACTIVATE 1
#define DVACT_QUIESCE 2
#define DVACT_SUSPEND 3
#define DVACT_RESUME 4
#define DVACT_WAKEUP 5
#define DVACT_POWERDOWN 6

struct device {
  enum devclass dv_class;
  int dv_unit;
  char dv_xname[16];
  struct device *dv_parent;
  int dv_flags;
};

struct cfattach {
  size_t ca_devsize;
  int (*ca_match)(struct device *, void *, void *);
  void (*ca_attach)(struct device *, struct device *, void *);
  int (*ca_detach)(struct device *, int);
  int (*ca_activate)(struct device *, int);
};

struct cfdriver {
  void **cd_devs;
  char *cd_name;
  enum devclass cd_class;
  int cd_indirect;
  int cd_ndevs;
};

/* Attaching runs after boot, never cold. */
extern int cold;

void config_mountroot(struct device *, void (*)(struct device *));

/*
 * Reads the named firmware through the program's firmware hook (bsd_host_firmware in host.h) into
 * memory the caller frees with free(*buffer, M_DEVBUF, *length). Returns an errno value.
 */
int loadfirmware(const char *name, u_char **buffer, size_t *length);

#endif
