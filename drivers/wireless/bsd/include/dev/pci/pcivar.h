/*
 * The PCI calls a driver makes, over a function the program has already claimed and mapped (struct
 * bsd_pci in bsd.h): configuration space through the program's mapping of it, register windows the
 * program mapped, and the one message interrupt the program programmed, MSI-X or MSI. A chipset tag
 * names the function, and a PCI tag only its node in the devicetree.
 */
#ifndef _DEV_PCI_PCIVAR_H_
#define _DEV_PCI_PCIVAR_H_

#include <machine/bus.h>
#include <sys/device.h>
#include <sys/types.h>

typedef u_int32_t pcireg_t;

#include <dev/pci/pcireg.h>

struct bsd_pci;
typedef struct bsd_pci *pci_chipset_tag_t;
typedef int pcitag_t;

/* The function's node in the devicetree; see dev/ofw/openfirm.h. */
#define PCITAG_NODE(tag) (tag)

/* Which interrupt pci_intr_map_msix or pci_intr_map_msi chose. */
typedef struct {
  int ih_type;
} pci_intr_handle_t;

struct pci_attach_args {
  bus_space_tag_t pa_iot;
  bus_space_tag_t pa_memt;
  bus_dma_tag_t pa_dmat;
  pci_chipset_tag_t pa_pc;
  pcitag_t pa_tag;
  pcireg_t pa_id;
  pcireg_t pa_class;
  pcireg_t pa_subsys;
};

struct pci_matchid {
  pci_vendor_id_t pm_vid;
  pci_product_id_t pm_pid;
};

pcireg_t pci_conf_read(pci_chipset_tag_t, pcitag_t, int);
void pci_conf_write(pci_chipset_tag_t, pcitag_t, int, pcireg_t);
int pci_get_capability(pci_chipset_tag_t, pcitag_t, int, int *, pcireg_t *);
int pci_matchbyid(struct pci_attach_args *, const struct pci_matchid *, int);

pcireg_t pci_mapreg_type(pci_chipset_tag_t, pcitag_t, int);
int pci_mapreg_map(struct pci_attach_args *, int, pcireg_t, int, bus_space_tag_t *,
                   bus_space_handle_t *, bus_addr_t *, bus_size_t *, bus_size_t);

/* Each returns 0 when the function's interrupt is of that kind. Line interrupts are never used. */
int pci_intr_map_msix(struct pci_attach_args *, int, pci_intr_handle_t *);
int pci_intr_map_msi(struct pci_attach_args *, pci_intr_handle_t *);
int pci_intr_map(struct pci_attach_args *, pci_intr_handle_t *);
const char *pci_intr_string(pci_chipset_tag_t, pci_intr_handle_t);
void *pci_intr_establish(pci_chipset_tag_t, pci_intr_handle_t, int, int (*)(void *), void *,
                         const char *);
void pci_intr_disestablish(pci_chipset_tag_t, void *);

#endif
