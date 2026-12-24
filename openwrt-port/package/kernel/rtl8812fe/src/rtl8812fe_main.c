// SPDX-License-Identifier: GPL-2.0-only
#include <linux/delay.h>
#include <linux/dma-mapping.h>
#include <linux/firmware.h>
#include <linux/io.h>
#include <linux/module.h>
#include <linux/moduleparam.h>
#include <linux/pci.h>
#include <linux/slab.h>
#include <linux/string.h>

#include "rtl8812fe_hw.h"
#include "rtl8812fe_txpage.h"

#define RTL8812FE_FW_NAME		"rtlwifi/rtl8812Ffw.bin"
#define RTL8812FE_SYS_CFG1		0x00f0U
#define RTL8812FE_MCUFW_CTRL		0x0080U
#define RTL8812FE_FIFO_HEAD		0x0204U
#define RTL8812FE_RX_RXBD_NUM		0x0382U
#define RTL8812FE_BCNQ_DOORBELL		0x0383U
#define RTL8812FE_BCNQ_DOORBELL_BIT	0x10U
#define RTL8812FE_BCNQ_DESC_MODE_SHIFT	13U
#define RTL8812FE_BCNQ_DESC_MODE_MASK	0x6000U
#define RTL8812FE_BCNQ_DESC_MODE_4SEG	1U
#define RTL8812FE_SYS_32_64_BIT		0x8000U
#define RTL8812FE_TXQ_CTRL_2		0x0422U
#define RTL8812FE_TXQ_STOP_BCNQ		0x40U
#define RTL8812FE_DDMA_CH0CTRL		0x1208U
#define RTL8812FE_TXPAGE_TIMEOUT_US	10000U
#define RTL8812FE_POLL_STEP_US		10U

static bool probe_fw;
module_param(probe_fw, bool, 0444);
MODULE_PARM_DESC(probe_fw,
		 "Opt-in M2b firmware load test via BAR2/DDMA (default 0, RF/TX disabled)");

static unsigned int cut_override;
module_param(cut_override, uint, 0444);
MODULE_PARM_DESC(cut_override,
		 "Optional cut_mask override (0 = auto from REG_SYS_CFG1)");

struct rtl8812fe_priv {
	struct pci_dev *pdev;
	void __iomem *mmio;
	struct rtl8812fe_hal hal;
	struct rtl8812fe_hw hw;
	struct rtl8812fe_txpage txpage;
	struct rtl8812fe_txbd *bcn_bd;
	dma_addr_t bcn_bd_dma;
	u8 *tx_buf;
	dma_addr_t tx_dma;
	bool pci_enabled;
	bool region_req;
	bool master_set;
	bool hw_active;
	bool dma_fenced;
};

static bool rtl8812fe_bar_valid(const struct resource *bar)
{
	return resource_type(bar) == IORESOURCE_MEM &&
	       !(bar->flags & (IORESOURCE_UNSET | IORESOURCE_DISABLED)) &&
	       bar->end >= bar->start &&
	       resource_size(bar) == RTL8812FE_BAR_SIZE;
}

static bool rtl8812fe_reg_ok(u16 reg, u32 width)
{
	return reg <= RTL8812FE_BAR_SIZE - width;
}

static u8 rtl8812fe_read8(void *ctx, u16 reg)
{
	const struct rtl8812fe_priv *priv = ctx;

	return rtl8812fe_reg_ok(reg, 1) ? ioread8(priv->mmio + reg) : 0xffU;
}

static void rtl8812fe_write8(void *ctx, u16 reg, u8 value)
{
	if (rtl8812fe_reg_ok(reg, 1)) {
		const struct rtl8812fe_priv *priv = ctx;

		iowrite8(value, priv->mmio + reg);
	}
}

static u16 rtl8812fe_read16(void *ctx, u16 reg)
{
	const struct rtl8812fe_priv *priv = ctx;

	return rtl8812fe_reg_ok(reg, 2) ? ioread16(priv->mmio + reg) : 0xffffU;
}

static void rtl8812fe_write16(void *ctx, u16 reg, u16 value)
{
	if (rtl8812fe_reg_ok(reg, 2)) {
		const struct rtl8812fe_priv *priv = ctx;

		iowrite16(value, priv->mmio + reg);
	}
}

static u32 rtl8812fe_read32(void *ctx, u16 reg)
{
	const struct rtl8812fe_priv *priv = ctx;

	return rtl8812fe_reg_ok(reg, 4) ? ioread32(priv->mmio + reg) : 0xffffffffU;
}

static void rtl8812fe_write32(void *ctx, u16 reg, u32 value)
{
	if (rtl8812fe_reg_ok(reg, 4)) {
		const struct rtl8812fe_priv *priv = ctx;

		iowrite32(value, priv->mmio + reg);
	}
}

static void rtl8812fe_udelay(void *ctx, u32 us)
{
	(void)ctx;
	if (us >= 1000U)
		mdelay(us / 1000U);
	if (us % 1000U)
		udelay(us % 1000U);
}

static bool rtl8812fe_txpage_submit_cb(void *ctx,
				       const struct rtl8812fe_txbd *bd,
				       u32 dma_addr, u32 total_len)
{
	struct rtl8812fe_priv *priv = ctx;
	u16 rxbd_num;
	u8 db;

	if (!priv->mmio || !priv->bcn_bd || !bd || !total_len ||
	    dma_addr != (u32)priv->tx_dma ||
	    total_len > RTL8812FE_TXPAGE_MAX_FRAME)
		return false;

	memcpy(priv->bcn_bd, bd, sizeof(*bd));
	dma_wmb();
	rxbd_num = ioread16(priv->mmio + RTL8812FE_RX_RXBD_NUM);
	rxbd_num &= ~(RTL8812FE_BCNQ_DESC_MODE_MASK | RTL8812FE_SYS_32_64_BIT);
	rxbd_num |= (u16)(RTL8812FE_BCNQ_DESC_MODE_4SEG <<
			  RTL8812FE_BCNQ_DESC_MODE_SHIFT);
	iowrite16(rxbd_num, priv->mmio + RTL8812FE_RX_RXBD_NUM);
	iowrite32((u32)priv->bcn_bd_dma, priv->mmio + RTL8812FE_BCN_BASE);
	iowrite32(0U, priv->mmio + RTL8812FE_BCN_BASE + 4U);
	dma_wmb();
	/* Match Hal88XXFirmware DownloadRsvdPage88XX doorbell (0x0383 BIT(4)). */
	db = ioread8(priv->mmio + RTL8812FE_BCNQ_DOORBELL);
	iowrite8(db | RTL8812FE_BCNQ_DOORBELL_BIT,
		 priv->mmio + RTL8812FE_BCNQ_DOORBELL);
	dma_wmb();
	return true;
}

static enum rtl8812fe_txpage_status
rtl8812fe_txpage_wait_cb(void *ctx, u32 dma_addr, u32 total_len, u32 timeout_us)
{
	struct rtl8812fe_priv *priv = ctx;
	u32 polls = timeout_us / RTL8812FE_POLL_STEP_US;

	if (!priv->mmio || dma_addr != (u32)priv->tx_dma || !total_len)
		return RTL8812FE_TXPAGE_ERR_ARG;
	if (!polls)
		polls = 1U;

	for (u32 i = 0; i < polls; i++) {
		u8 db = ioread8(priv->mmio + RTL8812FE_BCNQ_DOORBELL);

		dma_rmb();
		if (!(db & RTL8812FE_BCNQ_DOORBELL_BIT))
			return RTL8812FE_TXPAGE_OK;
		if (i + 1U < polls)
			udelay(RTL8812FE_POLL_STEP_US);
	}
	return RTL8812FE_TXPAGE_PENDING;
}

static bool rtl8812fe_txpage_fence_cb(void *ctx)
{
	const struct rtl8812fe_priv *priv = ctx;
	u8 txq;

	if (!priv->mmio)
		return false;

	txq = ioread8(priv->mmio + RTL8812FE_TXQ_CTRL_2);
	iowrite8(txq | RTL8812FE_TXQ_STOP_BCNQ, priv->mmio + RTL8812FE_TXQ_CTRL_2);
	iowrite32(0U, priv->mmio + RTL8812FE_BCN_BASE);
	iowrite32(0U, priv->mmio + RTL8812FE_BCN_BASE + 4U);
	dma_wmb();
	(void)ioread32(priv->mmio + RTL8812FE_BCN_BASE);
	return true;
}

static const struct rtl8812fe_txpage_ops rtl8812fe_txpage_ops = {
	.submit = rtl8812fe_txpage_submit_cb,
	.wait_done = rtl8812fe_txpage_wait_cb,
	.reset_fence = rtl8812fe_txpage_fence_cb,
};

static bool rtl8812fe_send_page_cb(void *ctx, const u8 *data, u32 len)
{
	struct rtl8812fe_priv *priv = ctx;

	return rtl8812fe_txpage_send_page(&priv->txpage, data, len);
}

static bool rtl8812fe_dma_aligned_ok(const void *cpu, dma_addr_t dma, size_t len)
{
	return cpu &&
	       IS_ALIGNED((uintptr_t)cpu, RTL8812FE_TXPAGE_ALIGN) &&
	       IS_ALIGNED((u64)dma, RTL8812FE_TXPAGE_ALIGN) &&
	       dma <= (dma_addr_t)(U32_MAX - len);
}

static int rtl8812fe_alloc_dma(struct rtl8812fe_priv *priv)
{
	struct device *dev = &priv->pdev->dev;
	struct rtl8812fe_txpage_cfg cfg;

	priv->bcn_bd = dma_alloc_coherent(dev, sizeof(*priv->bcn_bd),
					  &priv->bcn_bd_dma, GFP_KERNEL);
	if (!rtl8812fe_dma_aligned_ok(priv->bcn_bd, priv->bcn_bd_dma,
				      sizeof(*priv->bcn_bd)))
		return -ENOMEM;

	priv->tx_buf = dma_alloc_coherent(dev, RTL8812FE_TXPAGE_MAX_FRAME,
					  &priv->tx_dma, GFP_KERNEL);
	if (!rtl8812fe_dma_aligned_ok(priv->tx_buf, priv->tx_dma,
				      RTL8812FE_TXPAGE_MAX_FRAME))
		return -ENOMEM;

	cfg = (struct rtl8812fe_txpage_cfg){
		.ops = &rtl8812fe_txpage_ops,
		.ctx = priv,
		.buf = priv->tx_buf,
		.buf_cap = RTL8812FE_TXPAGE_MAX_FRAME,
		.dma_addr = (u32)priv->tx_dma,
		.timeout_us = RTL8812FE_TXPAGE_TIMEOUT_US,
		.max_seg_bytes = 0,
	};
	if (rtl8812fe_txpage_init(&priv->txpage, &cfg) != RTL8812FE_TXPAGE_OK)
		return -EINVAL;
	return 0;
}

static void rtl8812fe_free_dma(struct rtl8812fe_priv *priv)
{
	struct device *dev = &priv->pdev->dev;

	if (priv->dma_fenced) {
		dev_err(dev, "DMA fence failed; retaining coherent staging buffers\n");
		return;
	}
	if (priv->tx_buf) {
		dma_free_coherent(dev, RTL8812FE_TXPAGE_MAX_FRAME,
				  priv->tx_buf, priv->tx_dma);
		priv->tx_buf = NULL;
	}
	if (priv->bcn_bd) {
		dma_free_coherent(dev, sizeof(*priv->bcn_bd),
				  priv->bcn_bd, priv->bcn_bd_dma);
		priv->bcn_bd = NULL;
	}
}

static void rtl8812fe_cleanup(struct rtl8812fe_priv *priv)
{
	struct pci_dev *pdev = priv->pdev;

	if (priv->hw_active) {
		enum rtl8812fe_result off_rc = rtl8812fe_pwr_off(&priv->hw);

		if (off_rc != RTL8812FE_OK)
			dev_warn(&pdev->dev, "pwr_off returned %d (step %d)\n",
				 off_rc, priv->hw.step);
		priv->hw_active = false;
	}
	if (priv->master_set) {
		pci_clear_master(pdev);
		priv->master_set = false;
	}
	if (priv->tx_buf && priv->mmio && !rtl8812fe_txpage_reset(&priv->txpage))
		priv->dma_fenced = true;
	rtl8812fe_free_dma(priv);
	if (priv->mmio) {
		pci_iounmap(pdev, priv->mmio);
		priv->mmio = NULL;
	}
	if (priv->region_req) {
		pci_release_region(pdev, RTL8812FE_BAR);
		priv->region_req = false;
	}
	if (priv->pci_enabled) {
		pci_disable_device(pdev);
		priv->pci_enabled = false;
	}
}

static u8 rtl8812fe_detect_cut_mask(struct rtl8812fe_priv *priv)
{
	u32 cfg = ioread32(priv->mmio + RTL8812FE_SYS_CFG1);
	u32 ver = (cfg >> 12U) & 0x0fU;
	u8 mask = (u8)(ver <= 5U ? (RTL8812FE_CUT_A << ver) : RTL8812FE_CUT_A);

	if (cut_override && cut_override <= 0xffU)
		mask = (u8)cut_override;
	dev_info(&priv->pdev->dev,
		 "SYS_CFG1=0x%08x chip_ver=%u cut_mask=0x%02x (override=0x%02x)\n",
		 cfg, ver, mask, cut_override);
	return mask;
}

static void rtl8812fe_log_regs(const struct rtl8812fe_priv *priv,
			       const char *tag)
{
	dev_info(&priv->pdev->dev,
		 "%s: cfg1=0x%08x mcufw=0x%04x ddma=0x%08x rxbd=0x%04x fifo=0x%04x\n",
		 tag,
		 ioread32(priv->mmio + RTL8812FE_SYS_CFG1),
		 ioread16(priv->mmio + RTL8812FE_MCUFW_CTRL),
		 ioread32(priv->mmio + RTL8812FE_DDMA_CH0CTRL),
		 ioread16(priv->mmio + RTL8812FE_RX_RXBD_NUM),
		 ioread16(priv->mmio + RTL8812FE_FIFO_HEAD));
}

static void rtl8812fe_init_hal_hw(struct rtl8812fe_priv *priv)
{
	priv->hal = (struct rtl8812fe_hal){
		.ctx = priv,
		.read8 = rtl8812fe_read8,
		.write8 = rtl8812fe_write8,
		.read16 = rtl8812fe_read16,
		.write16 = rtl8812fe_write16,
		.read32 = rtl8812fe_read32,
		.write32 = rtl8812fe_write32,
		.udelay = rtl8812fe_udelay,
	};
	priv->hw = (struct rtl8812fe_hw){
		.io = &priv->hal,
		.send_page = rtl8812fe_send_page_cb,
		.interface_mask = RTL8812FE_PCI_MASK,
		.cut_mask = rtl8812fe_detect_cut_mask(priv),
	};
}

static int rtl8812fe_setup_pci(struct rtl8812fe_priv *priv)
{
	struct pci_dev *pdev = priv->pdev;
	int ret;

	ret = pci_enable_device_mem(pdev);
	if (ret)
		return ret;
	priv->pci_enabled = true;

	ret = dma_set_mask_and_coherent(&pdev->dev, DMA_BIT_MASK(32));
	if (ret)
		return ret;

	ret = pci_request_region(pdev, RTL8812FE_BAR, "rtl8812fe");
	if (ret)
		return ret;
	priv->region_req = true;

	priv->mmio = pci_iomap(pdev, RTL8812FE_BAR, RTL8812FE_BAR_SIZE);
	if (!priv->mmio)
		return -ENOMEM;

	pci_set_master(pdev);
	priv->master_set = true;
	return 0;
}

static int rtl8812fe_load_fw_checked(struct rtl8812fe_priv *priv,
				     const struct firmware *fw,
				     const struct rtl8812fe_fw_info *info)
{
	enum rtl8812fe_result res;

	rtl8812fe_init_hal_hw(priv);
	res = rtl8812fe_pwr_on(&priv->hw);
	if (res != RTL8812FE_OK) {
		dev_err(&priv->pdev->dev, "pwr_on failed: res=%d step=%d state=%d\n",
			res, priv->hw.step, priv->hw.state);
		rtl8812fe_log_regs(priv, "pwr_on_fail");
		priv->hw_active = (priv->hw.state != RTL8812FE_DISABLED);
		return -EIO;
	}
	priv->hw_active = true;

	res = rtl8812fe_fw_load(&priv->hw, fw->data, fw->size);
	if (res != RTL8812FE_OK) {
		dev_err(&priv->pdev->dev, "fw_load failed: res=%d step=%d state=%d\n",
			res, priv->hw.step, priv->hw.state);
		rtl8812fe_log_regs(priv, "fw_load_fail");
		priv->hw_active = (priv->hw.state != RTL8812FE_DISABLED);
		return -EIO;
	}

	rtl8812fe_log_regs(priv, "fw_load_ok");
	dev_info(&priv->pdev->dev,
		 "FW loaded (RF/TX off): ver=0x%04x sub=%u.%u build=%04u-%02u-%02u dmem=%u imem=%u emem=%u\n",
		 info->version, info->subversion, info->subindex,
		 info->year, info->month, info->day,
		 info->dmem, info->imem, info->emem);
	return 0;
}

static int rtl8812fe_probe_fw_mode(struct pci_dev *pdev)
{
	struct rtl8812fe_fw_info info = { 0 };
	const struct firmware *fw = NULL;
	struct rtl8812fe_priv *priv;
	int ret;

	ret = request_firmware(&fw, RTL8812FE_FW_NAME, &pdev->dev);
	if (ret) {
		dev_err(&pdev->dev, "request_firmware(%s) failed: %d\n",
			RTL8812FE_FW_NAME, ret);
		return ret;
	}
	if (!rtl8812fe_fw_parse(fw->data, fw->size, &info)) {
		dev_err(&pdev->dev, "invalid HALMAC firmware image (%zu B)\n",
			fw->size);
		ret = -EINVAL;
		goto out_fw;
	}

	priv = kzalloc(sizeof(*priv), GFP_KERNEL);
	if (!priv) {
		ret = -ENOMEM;
		goto out_fw;
	}
	priv->pdev = pdev;

	ret = rtl8812fe_setup_pci(priv);
	if (ret)
		goto out_cleanup;
	ret = rtl8812fe_alloc_dma(priv);
	if (ret)
		goto out_cleanup;
	ret = rtl8812fe_load_fw_checked(priv, fw, &info);
	if (ret)
		goto out_cleanup;

	release_firmware(fw);
	pci_set_drvdata(pdev, priv);
	return 0;

out_cleanup:
	rtl8812fe_cleanup(priv);
	if (!priv->dma_fenced)
		kfree(priv);
out_fw:
	release_firmware(fw);
	return ret;
}

static int rtl8812fe_probe(struct pci_dev *pdev, const struct pci_device_id *id)
{
	const struct resource *bar = &pdev->resource[RTL8812FE_BAR];

	dev_info(&pdev->dev,
		 "RTL8812FR %04x:%04x rev %02x BAR2 %pR (probe_fw=%d)\n",
		 id->vendor, id->device, pdev->revision, bar, probe_fw);
	if (!rtl8812fe_bar_valid(bar)) {
		dev_warn(&pdev->dev, "expected a 64 KiB memory BAR2\n");
		return -ENODEV;
	}
	if (!probe_fw)
		return -ENODEV;

	return rtl8812fe_probe_fw_mode(pdev);
}

static void rtl8812fe_remove(struct pci_dev *pdev)
{
	struct rtl8812fe_priv *priv = pci_get_drvdata(pdev);

	if (!priv)
		return;
	pci_set_drvdata(pdev, NULL);
	rtl8812fe_cleanup(priv);
	if (!priv->dma_fenced)
		kfree(priv);
}

static const struct pci_device_id rtl8812fe_ids[] = {
	{ PCI_DEVICE(RTL8812FE_VENDOR_ID, RTL8812FE_DEVICE_ID) },
	{}
};
MODULE_DEVICE_TABLE(pci, rtl8812fe_ids);

static struct pci_driver rtl8812fe_driver = {
	.name = "rtl8812fe",
	.id_table = rtl8812fe_ids,
	.probe = rtl8812fe_probe,
	.remove = rtl8812fe_remove,
};
module_pci_driver(rtl8812fe_driver);

MODULE_DESCRIPTION("Realtek RTL8812FR PCIe probe and opt-in M2b FW loader");
MODULE_LICENSE("GPL v2");
