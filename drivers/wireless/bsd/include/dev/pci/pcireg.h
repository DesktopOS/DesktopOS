/*
 * The PCI configuration space layout the layer and iwm use, as OpenBSD's <dev/pci/pcireg.h> names
 * it. Written here rather than vendored: OpenBSD's file carries an advertising clause the rest of
 * external/openbsd does not, for a few dozen constants the PCI specifications define.
 */
#ifndef _DEV_PCI_PCIREG_H_
#define _DEV_PCI_PCIREG_H_

#include <sys/types.h>

typedef u_int16_t pci_vendor_id_t;
typedef u_int16_t pci_product_id_t;

#define PCI_ID_REG 0x00
#define PCI_VENDOR_SHIFT 0
#define PCI_VENDOR_MASK 0xffff
#define PCI_VENDOR(id) (((id) >> PCI_VENDOR_SHIFT) & PCI_VENDOR_MASK)
#define PCI_PRODUCT_SHIFT 16
#define PCI_PRODUCT_MASK 0xffff
#define PCI_PRODUCT(id) (((id) >> PCI_PRODUCT_SHIFT) & PCI_PRODUCT_MASK)

#define PCI_COMMAND_STATUS_REG 0x04
#define PCI_COMMAND_INTERRUPT_DISABLE 0x00000400
#define PCI_STATUS_CAPLIST_SUPPORT 0x00100000

#define PCI_CLASS_REG 0x08

#define PCI_MAPREG_START 0x10
#define PCI_MAPREG_END 0x28
#define PCI_MAPREG_TYPE_MASK 0x00000001
#define PCI_MAPREG_TYPE(mr) ((mr) & PCI_MAPREG_TYPE_MASK)
#define PCI_MAPREG_TYPE_MEM 0x00000000
#define PCI_MAPREG_TYPE_IO 0x00000001
#define PCI_MAPREG_MEM_TYPE_MASK 0x00000006
#define PCI_MAPREG_MEM_TYPE(mr) ((mr) & PCI_MAPREG_MEM_TYPE_MASK)
#define PCI_MAPREG_MEM_TYPE_32BIT 0x00000000
#define PCI_MAPREG_MEM_TYPE_64BIT 0x00000004

#define PCI_SUBSYS_ID_REG 0x2c

#define PCI_CAPLISTPTR_REG 0x34
#define PCI_CAPLIST_PTR(cpr) ((cpr) & 0xff)
#define PCI_CAPLIST_NEXT(cr) (((cr) >> 8) & 0xff)
#define PCI_CAPLIST_CAP(cr) ((cr) & 0xff)

#define PCI_CAP_PWRMGMT 0x01
#define PCI_CAP_MSI 0x05
#define PCI_CAP_PCIEXPRESS 0x10
#define PCI_CAP_MSIX 0x11

/* Offsets within the PCI Express capability. */
#define PCI_PCIE_LCSR 0x10
#define PCI_PCIE_LCSR_ASPM_L0S 0x00000001
#define PCI_PCIE_LCSR_ASPM_L1 0x00000002
#define PCI_PCIE_DCSR2 0x28
#define PCI_PCIE_DCSR2_LTREN 0x00000400

#endif
