/*
 * PCI and autoconfiguration for one OpenBSD driver on a function the program has claimed (struct
 * bsd_pci in bsd.h), and loadfirmware over the program's firmware reader. See drivers/wireless.md.
 */
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/device.h>
#include <sys/malloc.h>
#include <sys/socket.h>
#include <machine/bus.h>
#include <dev/ofw/openfirm.h>
#include <dev/pci/pcireg.h>
#include <dev/pci/pcivar.h>
#include <net/if.h>
#include <net/if_var.h>

#include "bsd.h"
#include "host.h"

int cold = 0;

/* The one function there is, for the calls that name only a node. */
static const struct bsd_pci *described;

static const struct bsd_property *find_property(int node, const char *name) {
  for (size_t i = 0; node != 0 && i < described->property_count; ++i) {
    if (strcmp(described->properties[i].name, name) == 0) {
      return &described->properties[i];
    }
  }
  return NULL;
}

int OF_getproplen(int node, const char *name) {
  const struct bsd_property *property = find_property(node, name);
  return property != NULL ? (int)property->length : -1;
}

int OF_getprop(int node, const char *name, void *into, int length) {
  const struct bsd_property *property = find_property(node, name);
  if (property == NULL) {
    return -1;
  }
  memcpy(into, property->value, min((size_t)length, property->length));
  return (int)property->length;
}

pcireg_t pci_conf_read(pci_chipset_tag_t pc, pcitag_t tag, int reg) {
  (void)tag;
  return *(volatile pcireg_t *)((volatile char *)pc->configuration + (reg & ~3));
}

void pci_conf_write(pci_chipset_tag_t pc, pcitag_t tag, int reg, pcireg_t value) {
  (void)tag;
  *(volatile pcireg_t *)((volatile char *)pc->configuration + (reg & ~3)) = value;
}

int pci_get_capability(pci_chipset_tag_t pc, pcitag_t tag, int capability, int *offset,
                       pcireg_t *value) {
  pcireg_t status = pci_conf_read(pc, tag, PCI_COMMAND_STATUS_REG);
  if (!(status & PCI_STATUS_CAPLIST_SUPPORT)) {
    return 0;
  }
  int at = PCI_CAPLIST_PTR(pci_conf_read(pc, tag, PCI_CAPLISTPTR_REG));
  /* A list longer than configuration space can hold is a loop. */
  for (int steps = 0; at != 0 && steps < 48; ++steps) {
    pcireg_t entry = pci_conf_read(pc, tag, at);
    if (PCI_CAPLIST_CAP(entry) == capability) {
      if (offset != NULL) {
        *offset = at;
      }
      if (value != NULL) {
        *value = entry;
      }
      return 1;
    }
    at = PCI_CAPLIST_NEXT(entry);
  }
  return 0;
}

int pci_matchbyid(struct pci_attach_args *pa, const struct pci_matchid *ids, int count) {
  for (int i = 0; i < count; ++i) {
    if (PCI_VENDOR(pa->pa_id) == ids[i].pm_vid && PCI_PRODUCT(pa->pa_id) == ids[i].pm_pid) {
      return 1;
    }
  }
  return 0;
}

pcireg_t pci_mapreg_type(pci_chipset_tag_t pc, pcitag_t tag, int reg) {
  pcireg_t bar = pci_conf_read(pc, tag, reg);
  if (PCI_MAPREG_TYPE(bar) == PCI_MAPREG_TYPE_IO) {
    return PCI_MAPREG_TYPE_IO;
  }
  return PCI_MAPREG_TYPE_MEM | PCI_MAPREG_MEM_TYPE(bar);
}

/* Windows were mapped by the program; this only finds the one the register names. */
int pci_mapreg_map(struct pci_attach_args *pa, int reg, pcireg_t type, int flags,
                   bus_space_tag_t *tag, bus_space_handle_t *handle, bus_addr_t *base,
                   bus_size_t *size, bus_size_t maximum) {
  (void)flags;
  int index = (reg - PCI_MAPREG_START) / 4;
  if (reg < PCI_MAPREG_START || reg >= PCI_MAPREG_END || (reg & 3) != 0 ||
      PCI_MAPREG_TYPE(type) != PCI_MAPREG_TYPE_MEM || pa->pa_pc->windows[index] == NULL) {
    return EINVAL;
  }
  bus_size_t mapped = pa->pa_pc->window_sizes[index];
  if (maximum != 0 && mapped > maximum) {
    mapped = maximum;
  }
  if (tag != NULL) {
    *tag = 0;
  }
  *handle = (bus_space_handle_t)pa->pa_pc->windows[index];
  if (base != NULL) {
    /* The bus address of a window is the program's; drivers only use the mapping. */
    *base = 0;
  }
  if (size != NULL) {
    *size = mapped;
  }
  return 0;
}

int pci_intr_map_msix(struct pci_attach_args *pa, int vector, pci_intr_handle_t *handle) {
  if (pa->pa_pc->interrupt != BSD_PCI_MSIX || vector != 0) {
    return 1;
  }
  handle->ih_type = BSD_PCI_MSIX;
  return 0;
}

int pci_intr_map_msi(struct pci_attach_args *pa, pci_intr_handle_t *handle) {
  if (pa->pa_pc->interrupt != BSD_PCI_MSI) {
    return 1;
  }
  handle->ih_type = BSD_PCI_MSI;
  return 0;
}

int pci_intr_map(struct pci_attach_args *pa, pci_intr_handle_t *handle) {
  (void)pa, (void)handle;
  return 1;
}

const char *pci_intr_string(pci_chipset_tag_t pc, pci_intr_handle_t handle) {
  (void)pc;
  return handle.ih_type == BSD_PCI_MSIX ? "msix" : "msi";
}

void *pci_intr_establish(pci_chipset_tag_t pc, pci_intr_handle_t handle, int level,
                         int (*function)(void *), void *argument, const char *name) {
  (void)handle, (void)level, (void)name;
  if (pc->handler != NULL) {
    return NULL;
  }
  pc->handler = function;
  pc->handler_argument = argument;
  return pc;
}

void pci_intr_disestablish(pci_chipset_tag_t pc, void *cookie) {
  (void)cookie;
  pc->handler = NULL;
  pc->handler_argument = NULL;
}

int bsd_pci_interrupt(struct bsd_pci *pci) {
  return pci->handler != NULL ? pci->handler(pci->handler_argument) : 0;
}

/*
 * Hooks a driver defers until the root file system is mounted, which here has always happened.
 * bsd_pci_attach runs them once the attach function returns, as the kernel would once it mounts
 * root after attaching every device.
 */
struct mountroot_hook {
  struct device *device;
  void (*function)(struct device *);
  TAILQ_ENTRY(mountroot_hook) entries;
};
static TAILQ_HEAD(, mountroot_hook) mountroot_hooks = TAILQ_HEAD_INITIALIZER(mountroot_hooks);

void config_mountroot(struct device *device, void (*function)(struct device *)) {
  struct mountroot_hook *hook = malloc(sizeof(*hook), M_DEVBUF, M_WAITOK);
  hook->device = device;
  hook->function = function;
  TAILQ_INSERT_TAIL(&mountroot_hooks, hook, entries);
}

struct ifnet *bsd_pci_attach(struct bsd_pci *pci, const struct cfattach *driver, const char *name,
                             struct device **result) {
  struct pci_attach_args pa = {
      .pa_iot = 0,
      .pa_memt = 0,
      .pa_dmat = &bsd_bus_dma_tag,
      .pa_pc = pci,
      .pa_tag = pci->property_count != 0,
  };
  described = pci;
  pa.pa_id = pci_conf_read(pci, 0, PCI_ID_REG);
  pa.pa_class = pci_conf_read(pci, 0, PCI_CLASS_REG);
  pa.pa_subsys = pci_conf_read(pci, 0, PCI_SUBSYS_ID_REG);

  *result = NULL;
  if (!driver->ca_match(NULL, NULL, &pa)) {
    return NULL;
  }

  struct device *device = malloc(driver->ca_devsize, M_DEVBUF, M_WAITOK | M_ZERO);
  strlcpy(device->dv_xname, name, sizeof(device->dv_xname));
  device->dv_class = DV_IFNET;
  *result = device;

  struct ifnet *before = TAILQ_LAST(&ifnetlist, ifnet_head);
  driver->ca_attach(NULL, device, &pa);
  struct ifnet *attached = TAILQ_LAST(&ifnetlist, ifnet_head);

  struct mountroot_hook *hook;
  while ((hook = TAILQ_FIRST(&mountroot_hooks)) != NULL) {
    TAILQ_REMOVE(&mountroot_hooks, hook, entries);
    hook->function(hook->device);
    free(hook, M_DEVBUF, sizeof(*hook));
  }

  return attached != before ? attached : NULL;
}

int loadfirmware(const char *name, u_char **buffer, size_t *length) {
  void *data;
  size_t size;
  if (bsd_host_firmware(name, &data, &size) != 0) {
    return ENOENT;
  }
  /* Freed with free(9), which is the host's heap as bsd_host_allocate's is. */
  *buffer = data;
  *length = size;
  return 0;
}
