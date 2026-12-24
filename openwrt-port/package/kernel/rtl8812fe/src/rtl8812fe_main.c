// SPDX-License-Identifier: GPL-2.0-only
#include <linux/module.h>
#include <linux/pci.h>

#include "rtl8812fe_proto.h"

static const struct pci_device_id rtl8812fe_ids[] = {
	{ PCI_DEVICE(RTL8812FE_VENDOR_ID, RTL8812FE_DEVICE_ID) },
	{}
};
MODULE_DEVICE_TABLE(pci, rtl8812fe_ids);

static int rtl8812fe_probe(struct pci_dev *pdev, const struct pci_device_id *id)
{
	const struct resource *bar = &pdev->resource[RTL8812FE_BAR];

	dev_info(&pdev->dev, "RTL8812FR %04x:%04x rev %02x BAR2 %pR (probe only)\n",
		 id->vendor, id->device, pdev->revision, bar);
	if (resource_type(bar) != IORESOURCE_MEM ||
	    bar->flags & (IORESOURCE_UNSET | IORESOURCE_DISABLED) ||
	    bar->end < bar->start || resource_size(bar) != RTL8812FE_BAR_SIZE)
		dev_warn(&pdev->dev, "expected a 64 KiB memory BAR2\n");

	return -ENODEV;
}

static struct pci_driver rtl8812fe_driver = {
	.name = "rtl8812fe",
	.id_table = rtl8812fe_ids,
	.probe = rtl8812fe_probe,
};
module_pci_driver(rtl8812fe_driver);

MODULE_DESCRIPTION("Realtek RTL8812FR PCIe metadata probe");
MODULE_LICENSE("GPL v2");
