// SPDX-License-Identifier: GPL-2.0-only
/* Power-on, firmware download, and calibration loader for RTL8192FE. */
#include <linux/crc32.h>
#include <linux/delay.h>
#include <linux/firmware.h>
#include <linux/slab.h>

#include "rtl8192fe.h"

struct rtl92fe_fw_hdr {
	__le16 signature;
	u8 category;
	u8 function;
	__le16 version;
	u8 subversion;
	u8 rsvd1;
	u8 month;
	u8 day;
	u8 hour;
	u8 minute;
	__le16 ramcodesize;
	__le16 rsvd2;
	__le32 svnidx;
	__le32 rsvd3;
	__le32 rsvd4;
	__le32 rsvd5;
} __packed;

static bool rtl92fe_bar_dead(struct rtl92fe_priv *priv, u16 reg)
{
	return pci_channel_offline(priv->pdev) ||
	       rtl_r32(priv, reg & (u16)~3u) == 0xffffffffu;
}

static int rtl92fe_poll8(struct rtl92fe_priv *priv, u16 reg, u8 mask, u8 target,
			 int max_loops)
{
	int t;
	u8 v = 0;

	for (t = 0; t < max_loops; t++) {
		if (rtl92fe_bar_dead(priv, reg)) {
			pci_err(priv->pdev, "poll8 0x%04x BAR inaccessible\n", reg);
			return -EIO;
		}
		v = rtl_r8(priv, reg);
		if ((v & mask) == target)
			return 0;
		udelay(50);
	}
	pci_err(priv->pdev, "poll8 0x%04x mask=0x%02x target=0x%02x timeout (last=0x%02x)\n",
		reg, mask, target, v);
	return -ETIMEDOUT;
}

static int rtl92fe_power_off_drain_tx(struct rtl92fe_priv *priv)
{
	u32 pend = 0;
	int t;

	for (t = 0; t < 200; t++) {
		pend = rtl_r32(priv, 0x05f8);
		if (!pend)
			return 0;
		if (pend == 0xffffffffu || pci_channel_offline(priv->pdev))
			return -EIO;
		if (pend == RTL92FE_PWR_GATED32) {
			pci_info(priv->pdev,
				 "MAC power-gated during power_off drain (0x05f8=0x%08x), skipping wait\n",
				 pend);
			return 0;
		}
		udelay(50);
	}
	priv->tx_drain_timeout_cnt++;
	pci_warn(priv->pdev, "power_off TX drain timeout (0x05f8=0x%08x)\n",
		 pend);
	return -ETIMEDOUT;
}

int rtl92fe_power_off(struct rtl92fe_priv *priv)
{
	u32 pcie_ctrl;
	u16 func_en;
	int rc, poll_rc;

	if (pci_channel_offline(priv->pdev))
		return -ENODEV;

	func_en = rtl_r16(priv, REG_SYS_FUNC_EN);
	pcie_ctrl = rtl_r32(priv, REG_PCIE_CTRL);
	if (func_en == 0xffffu || pcie_ctrl == 0xffffffffu) {
		pci_err(priv->pdev, "BAR inaccessible during power_off (func_en=0x%04x)\n",
			func_en);
		return -EIO;
	}
	if (func_en == RTL92FE_PWR_GATED16 && pcie_ctrl == RTL92FE_PWR_GATED32) {
		pci_info(priv->pdev,
			 "MAC already power-gated during power_off (func_en=0x%04x), skipping\n",
			 func_en);
		return 0;
	}

	/* Mirror OEM StopHW88XX + 8192F enter_lps_flow + card_disable_flow. */
	rtl_rmw8(priv, REG_RSV_CTRL, BIT(1), 0x00);
	rtl_w32(priv, REG_HIMR0, 0);
	rtl_w32(priv, REG_HIMR1, 0);
	rtl_w32(priv, REG_HSIMR, 0);

	rtl_rmw8(priv, REG_RSV_CTRL + 1, BIT(0), 0x00);
	rtl_w16(priv, REG_SYS_FUNC_EN,
		rtl_r16(priv, REG_SYS_FUNC_EN) & ~BIT_FEN_CPUEN);

	rtl_w32(priv, REG_PCIE_CTRL, rtl_r32(priv, REG_PCIE_CTRL) | 0x7fffu);
	mdelay(5);

	rtl_w8(priv, REG_RF_CTRL, 0x00);
	rtl_w8(priv, REG_8051FW_CTRL, 0x00);
	rtl_w32(priv, REG_BD_RWPTR_CLR, 0x3fffffffu);

	/* rtl8192F_enter_lps_flow */
	rtl_w8(priv, REG_PCIE_CTRL + 1, 0xff);
	rtl_w8(priv, REG_TXPAUSE, 0xff);
	rc = rtl92fe_power_off_drain_tx(priv);
	if (rc == -EIO)
		return -EIO;

	rtl_rmw8(priv, REG_SYS_FUNC_EN, BIT(0), 0x00);
	udelay(1);
	rtl_rmw8(priv, REG_SYS_FUNC_EN, BIT(1), 0x00);
	rtl_w8(priv, REG_CR, 0x03);
	rtl_rmw8(priv, REG_CR + 1, BIT(1), 0x00);
	rtl_rmw8(priv, REG_DUAL_TSF_RST, BIT(5), BIT(5));

	/* rtl8192F_card_disable_flow (ACT_TO_CARDEMU + CARDEMU_TO_CARDDIS) */
	rtl_rmw8(priv, REG_SYS_FUNC_EN, BIT(0), 0x00);
	rtl_rmw8(priv, 0x0049, BIT(1), 0x00);
	rtl_rmw8(priv, 0x0006, BIT(0), BIT(0));
	rtl_rmw8(priv, 0x0005, BIT(1), BIT(1));
	poll_rc = rtl92fe_poll8(priv, 0x0005, BIT(1), 0x00, 2000);
	if (poll_rc == -EIO)
		return -EIO;
	if (poll_rc && !rc)
		rc = poll_rc;
	rtl_rmw8(priv, 0x0005, BIT(3) | BIT(4), BIT(3) | BIT(4));

	rtl_rmw8(priv, REG_RSV_CTRL + 1, BIT(3), 0x00);
	rtl_rmw8(priv, REG_RSV_CTRL + 1, BIT(3), BIT(3));
	rtl_w8(priv, REG_RSV_CTRL, 0x0e);
	return rc;
}

int rtl92fe_reset_dirty_hw(struct rtl92fe_priv *priv)
{
	u16 func_en;
	bool mac_io_on;

	if (pci_channel_offline(priv->pdev))
		return -ENODEV;

	func_en = rtl_r16(priv, REG_SYS_FUNC_EN);
	if (func_en == 0xffffu) {
		pci_err(priv->pdev, "BAR inaccessible during reset check (SYS_FUNC_EN=0xffff)\n");
		return -EIO;
	}

	if (func_en == RTL92FE_PWR_GATED16) {
		pci_info(priv->pdev,
			 "cold power-gated HW (SYS_FUNC_EN=0x%04x), skipping dirty reset\n",
			 func_en);
		return 0;
	}

	mac_io_on = (func_en & (BIT_FEN_MREGEN | BIT_FEN_DCORE)) ==
		    (BIT_FEN_MREGEN | BIT_FEN_DCORE);

	if (!mac_io_on && !(func_en & BIT_FEN_CPUEN))
		return 0;

	pci_info(priv->pdev, "MAC IO already active (SYS_FUNC_EN=0x%04x), resetting HW\n",
		 func_en);
	/* Mirror OEM ResetHWForSurprise88XX + StopHW88XX */
	rtl_rmw8(priv, REG_RSV_CTRL, BIT(1), 0x00);
	rtl_rmw8(priv, REG_PMC_DBG_CTRL2, BIT(2), BIT(2));
	rtl_w8(priv, REG_CR, 0x00);
	rtl_rmw8(priv, REG_SYS_FUNC_EN + 1, BIT(0), 0x00);
	rtl_rmw8(priv, REG_SYS_FUNC_EN + 1, BIT(0), BIT(0));
	rtl_rmw8(priv, REG_PMC_DBG_CTRL2, BIT(2), 0x00);
	return rtl92fe_power_off(priv);
}

int rtl92fe_init_pon(struct rtl92fe_priv *priv, int clk_mhz)
{
	u32 v32;
	u16 w;
	int round, rc;

	rtl_w8(priv, REG_RSV_CTRL, 0x00);

	v32 = rtl_r32(priv, REG_AFE_CTRL5) & ~REF_SEL_MASK;
	v32 |= ((clk_mhz == 25) ? 1u : 0u) << REF_SEL_SHIFT;
	rtl_w32(priv, REG_AFE_CTRL5, v32);

	/* CARDDIS_TO_CARDEMU (PCIe) */
	rtl_rmw8(priv, 0x0005, BIT(3) | BIT(7), 0x00);
	rtl_rmw8(priv, 0x0005, BIT(3) | BIT(4), 0x00);
	rtl_w8(priv, 0x0301, 0x00);

	/* CARDEMU_TO_ACT (PCIe) */
	rtl_rmw8(priv, 0x0005, BIT(4) | BIT(3) | BIT(2), 0x00);
	rtl_rmw8(priv, 0x0075, BIT(0), BIT(0));
	rc = rtl92fe_poll8(priv, 0x0006, BIT(1), BIT(1), 2000);
	if (rc)
		return rc;
	rtl_rmw8(priv, 0x0075, BIT(0), 0x00);
	rtl_rmw8(priv, 0x0006, BIT(0), BIT(0));
	rc = rtl92fe_poll8(priv, 0x0005, BIT(1) | BIT(0), 0x00, 2000);
	if (rc)
		return rc;
	rtl_rmw8(priv, 0x0005, BIT(7), 0x00);
	rtl_rmw8(priv, 0x0005, BIT(4) | BIT(3), 0x00);
	rtl_rmw8(priv, 0x007f, BIT(7), BIT(7));
	rtl_rmw8(priv, 0x0005, BIT(0), BIT(0));
	rc = rtl92fe_poll8(priv, 0x0005, BIT(0), 0x00, 2000);
	if (rc)
		return rc;
	rtl_rmw8(priv, 0x0010, BIT(6), BIT(6));
	rtl_rmw8(priv, 0x0049, BIT(1), BIT(1));
	rtl_rmw8(priv, 0x0063, BIT(1), 0x00);
	rtl_rmw8(priv, 0x0062, BIT(1), 0x00);
	rtl_rmw8(priv, 0x0058, BIT(0), BIT(0));
	rtl_rmw8(priv, 0x0068, BIT(3), 0x00);
	rtl_rmw8(priv, 0x001c, BIT(7), BIT(7));
	rtl_rmw8(priv, 0x0069, BIT(6), BIT(6));
	rtl_w8(priv, REG_RF_CTRL, 0x00);
	rtl_w8(priv, 0x007b, 0x00);
	rtl_w8(priv, REG_RF_CTRL, 0x07);
	rtl_w8(priv, 0x007b, 0x07);
	rtl_rmw8(priv, 0x0097, BIT(5), BIT(5));
	rtl_w8(priv, 0x00dc, 0xc4);
	rtl_rmw8(priv, 0x001c, BIT(7), 0x00);

	/* Post-pwrseq InitPON8192FE */
	rtl_rmw8(priv, REG_AFE_CTRL1, BIT(0), BIT(0));
	w = (rtl_r16(priv, REG_SYS_PW_CTRL) & 0xe7ffu) | 0x0800u;
	rtl_w16(priv, REG_SYS_PW_CTRL, w);
	for (round = 0; round < 10000; round++) {
		v32 = rtl_r32(priv, REG_SYS_PW_CTRL);
		if (v32 == 0xffffffffu || pci_channel_offline(priv->pdev)) {
			pci_err(priv->pdev, "InitPON PW_CTRL BAR inaccessible\n");
			return -EIO;
		}
		if (v32 & 0x00020000u)
			break;
		udelay(10);
	}
	if (round >= 10000) {
		pci_err(priv->pdev, "InitPON PW_CTRL 0x20000 wait timeout\n");
		return -ETIMEDOUT;
	}

	w = rtl_r16(priv, REG_SYS_PW_CTRL) & 0x7fffu;
	rtl_w16(priv, REG_SYS_PW_CTRL, w);
	w = rtl_r16(priv, REG_SYS_PW_CTRL) & 0xe7ffu;
	rtl_w16(priv, REG_SYS_PW_CTRL, w);
	usleep_range(1000, 1500);

	rtl_rmw8(priv, 0x0005, BIT(0), BIT(0));
	rc = rtl92fe_poll8(priv, 0x0005, BIT(0), 0x00, 1000);
	if (rc)
		return rc;

	rtl_rmw8(priv, REG_RSV_CTRL + 1, BIT(0), 0x00);
	w = rtl_r16(priv, REG_SYS_FUNC_EN) & ~BIT_FEN_CPUEN;
	rtl_w16(priv, REG_SYS_FUNC_EN, w);
	udelay(2);

	rtl_w8(priv, REG_TXPAUSE, 0x00);

	v32 = rtl_r32(priv, REG_SYS_CFG1);
	rtl_w8(priv, REG_LDO_SWR_CTRL, (v32 & BIT(24)) ? 0xc3 : 0x83);

	return 0;
}

int rtl92fe_load_fw(struct rtl92fe_priv *priv, const char *name)
{
	const struct firmware *fw = NULL;
	const struct rtl92fe_fw_hdr *hdr;
	const u8 *payload;
	size_t payload_len, i;
	u32 addr, verify_err = 0;
	u8 page, tmp;
	int rc, wait;

	rc = request_firmware(&fw, name, &priv->pdev->dev);
	if (rc) {
		pci_err(priv->pdev, "request_firmware(%s) failed: %d\n", name, rc);
		return rc;
	}

	if (fw->size <= FW_HDR_SIZE) {
		pci_err(priv->pdev, "firmware %s too small (%zu B)\n", name, fw->size);
		release_firmware(fw);
		return -EINVAL;
	}

	hdr = (const struct rtl92fe_fw_hdr *)fw->data;
	if ((le16_to_cpu(hdr->signature) & 0xfff0u) != 0x92f0u) {
		pci_err(priv->pdev, "unexpected FW signature 0x%04x\n",
			le16_to_cpu(hdr->signature));
		release_firmware(fw);
		return -EINVAL;
	}

	payload_len = le16_to_cpu(hdr->ramcodesize);
	if (payload_len == 0 || payload_len > 8 * FW_PAGE_SIZE ||
	    fw->size != FW_HDR_SIZE + payload_len) {
		pci_err(priv->pdev, "invalid FW size (%zu B, hdr ramcodesize=%zu B)\n",
			fw->size, payload_len);
		release_firmware(fw);
		return -EINVAL;
	}

	payload = fw->data + FW_HDR_SIZE;

	rtl_w8(priv, REG_8051FW_CTRL, 0x00);
	rtl_w8(priv, REG_8051FW_CTRL + 1, 0x01);
	rtl_w8(priv, REG_SYS_FUNC_EN + 1, rtl_r8(priv, REG_SYS_FUNC_EN + 1) | BIT(2));
	usleep_range(1000, 1500);
	rtl_w8(priv, REG_8051FW_CTRL, rtl_r8(priv, REG_8051FW_CTRL) | BIT_MCUFWDL_EN);
	usleep_range(1000, 1500);
	rtl_w32(priv, REG_8051FW_CTRL, rtl_r32(priv, REG_8051FW_CTRL) & 0xfff0ffffu);
	usleep_range(1000, 1500);

	/* Upload via 4 KiB pages at 0x4000 */
	page = 0;
	addr = FW_START_ADDR_92F;
	rtl_w8(priv, REG_8051FW_CTRL + 2, page);
	for (i = 0; i < payload_len; ) {
		if (i + 4 <= payload_len) {
			rtl_w32(priv, addr, le32_to_cpup((const __le32 *)(payload + i)));
			addr += 4;
			i += 4;
			if (addr == FW_START_ADDR_92F + FW_PAGE_SIZE && i < payload_len) {
				page++;
				addr = FW_START_ADDR_92F;
				rtl_w8(priv, REG_8051FW_CTRL + 2, page);
			}
		} else {
			rtl_w8(priv, addr, payload[i]);
			addr++;
			i++;
		}
	}

	rc = rtl92fe_poll8(priv, REG_8051FW_CTRL, BIT_FWDL_CHK_RPT,
			  BIT_FWDL_CHK_RPT, 2000);
	if (rc) {
		pci_err(priv->pdev, "FW download checksum not ready: %d\n", rc);
		release_firmware(fw);
		return rc;
	}
	rtl_w8(priv, REG_8051FW_CTRL + 2, rtl_r8(priv, REG_8051FW_CTRL + 2) & ~0x07);
	usleep_range(1000, 1500);
	page = 0;
	addr = FW_START_ADDR_92F;
	for (i = 0; i + 4 <= payload_len; i += 4) {
		u32 exp = le32_to_cpup((const __le32 *)(payload + i));
		u32 got = rtl_r32(priv, addr);

		if (got != exp)
			verify_err++;
		addr += 4;
		if (addr == FW_START_ADDR_92F + FW_PAGE_SIZE && i + 4 < payload_len) {
			page++;
			addr = FW_START_ADDR_92F;
			rtl_w8(priv, REG_8051FW_CTRL + 2, page);
		}
	}

	for (; i < payload_len; i++) {
		if (rtl_r8(priv, addr++) != payload[i])
			verify_err++;
	}

	if (verify_err || rtl92fe_bar_dead(priv, REG_8051FW_CTRL)) {
		pci_err(priv->pdev, "FW SRAM readback failed (mismatches=%u)\n",
			verify_err);
		release_firmware(fw);
		return -EIO;
	}

	tmp = rtl_r8(priv, REG_8051FW_CTRL) & ~BIT_MCUFWDL_EN;
	tmp |= BIT_MCUFWDL_RDY;
	rtl_w8(priv, REG_8051FW_CTRL, tmp);
	usleep_range(1000, 1500);
	rtl_w8(priv, REG_8051FW_CTRL + 1, 0x01);

	rtl_w8(priv, REG_RSV_CTRL + 1, rtl_r8(priv, REG_RSV_CTRL + 1) & ~BIT(0));
	rtl_w8(priv, REG_SYS_FUNC_EN + 1, rtl_r8(priv, REG_SYS_FUNC_EN + 1) & ~BIT(2));
	usleep_range(1000, 1500);
	rtl_w8(priv, REG_RSV_CTRL + 1, rtl_r8(priv, REG_RSV_CTRL + 1) | BIT(0));
	rtl_w8(priv, REG_SYS_FUNC_EN + 1, rtl_r8(priv, REG_SYS_FUNC_EN + 1) | BIT(2));

	for (wait = 0; wait < 200; wait++) {
		u32 fw_ctrl = rtl_r32(priv, REG_8051FW_CTRL);

		if (fw_ctrl == 0xffffffffu || pci_channel_offline(priv->pdev)) {
			pci_err(priv->pdev, "FW %s boot BAR inaccessible\n", name);
			release_firmware(fw);
			return -EIO;
		}
		tmp = (u8)fw_ctrl;
		if (tmp & BIT_WINTINI_RDY)
			break;
		usleep_range(5000, 6000);
	}

	if (!(tmp & BIT_WINTINI_RDY)) {
		pci_err(priv->pdev, "FW %s v%u.%u WINTINI_RDY timeout (0x80=0x%02x)\n",
			name, le16_to_cpu(hdr->version), hdr->subversion, tmp);
		release_firmware(fw);
		return -ETIMEDOUT;
	}

	pci_info(priv->pdev, "FW %s v%u.%u loaded (%zu B, boot=%d ms)\n",
		 name, le16_to_cpu(hdr->version), hdr->subversion, fw->size, wait * 5);

	release_firmware(fw);
	return 0;
}

int rtl92fe_load_cal(struct rtl92fe_priv *priv, const char *name)
{
	const struct firmware *fw = NULL;
	const struct rtl92fe_cal_blob *cal;
	u32 crc_calc, crc_stored;
	int i, rc;

	rc = request_firmware(&fw, name, &priv->pdev->dev);
	if (rc) {
		pci_err(priv->pdev, "request_firmware(%s) failed: %d\n", name, rc);
		return rc;
	}

	if (fw->size != R15_CAL_LEN) {
		pci_err(priv->pdev, "cal %s bad size %zu (expected %u)\n",
			name, fw->size, R15_CAL_LEN);
		rc = -EINVAL;
		goto out;
	}

	cal = (const struct rtl92fe_cal_blob *)fw->data;
	if (memcmp(cal->magic, R15_CAL_MAGIC, 4) != 0 ||
	    le16_to_cpu(cal->version) != R15_CAL_VERSION ||
	    le16_to_cpu(cal->total_len) != R15_CAL_LEN ||
	    le16_to_cpu(cal->flags) || cal->rsvd || le16_to_cpu(cal->rsvd2)) {
		pci_err(priv->pdev, "cal %s invalid header\n", name);
		rc = -EINVAL;
		goto out;
	}

	crc_calc = crc32_le(~0u, fw->data, R15_CAL_LEN - 4) ^ ~0u;
	crc_stored = le32_to_cpu(cal->crc32);
	if (crc_calc != crc_stored) {
		pci_err(priv->pdev, "cal %s CRC32 mismatch\n", name);
		rc = -EINVAL;
		goto out;
	}

	if (le16_to_cpu(cal->rfe_type) != 3 || cal->regd_etsi != 1 ||
	    cal->tx2path != 1 || cal->ther < 7 || cal->ther > 50 ||
	    cal->xcap < 1 || cal->xcap >= 0x3f) {
		pci_err(priv->pdev, "cal %s out-of-range fields\n", name);
		rc = -EINVAL;
		goto out;
	}

	for (i = 0; i < 14; i++) {
		if (cal->cck_a[i] > 0x3f || cal->cck_b[i] > 0x3f ||
		    cal->ht40_1s_a[i] > 0x3f || cal->ht40_1s_b[i] > 0x3f) {
			pci_err(priv->pdev, "cal %s invalid power index at ch%d\n",
				name, i + 1);
			rc = -EINVAL;
			goto out;
		}
	}

	/* These OEM fields are preserved in v1 but are not programmed. */
	if (cal->kfree_en || cal->pa_type || cal->tssi_en)
		pci_warn(priv->pdev, "cal includes unsupported KFREE/PA/TSSI metadata\n");

	memcpy(&priv->cal, cal, sizeof(priv->cal));
	priv->cal_loaded = true;
	rc = 0;
	pci_info(priv->pdev, "loaded %s (RFE=%u ther=%u xcap=%u tx2path=%u)\n",
		 name, le16_to_cpu(priv->cal.rfe_type), priv->cal.ther,
		 priv->cal.xcap, priv->cal.tx2path);

out:
	release_firmware(fw);
	return rc;
}
