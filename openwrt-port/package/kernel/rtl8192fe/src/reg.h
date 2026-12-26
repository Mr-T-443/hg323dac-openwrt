/* SPDX-License-Identifier: GPL-2.0-only */
/* Verified hardware register, TX/RX descriptor, and DMA definitions for RTL8192FE. */
#ifndef _RTL8192FE_REG_H
#define _RTL8192FE_REG_H

#include <linux/bits.h>
#include <linux/types.h>

/* Realtek power-gated/clock-gated bus sentinel (distinct from link-down 0xff..). */
#define RTL92FE_PWR_GATED16		0xeaeau
#define RTL92FE_PWR_GATED32		0xeaeaeaeau

/* Core SYS / Power / Firmware */
#define REG_SYS_ISO_CTRL		0x0000
#define REG_SYS_FUNC_EN			0x0002
#define  BIT_FEN_BBRSTB			BIT(0)
#define  BIT_FEN_BB_GLB_RSTN		BIT(1)
#define  BIT_FEN_CPUEN			BIT(10)
#define  BIT_FEN_DCORE			BIT(11)
#define  BIT_FEN_BB_ACTIVE		BIT(13)
#define  BIT_FEN_MREGEN			BIT(15)
#define REG_SYS_PW_CTRL			0x0004
#define REG_RSV_CTRL			0x001c
#define REG_RF_CTRL			0x001f
#define REG_AFE_CTRL1			0x0024
#define REG_AFE_CTRL2			0x0028
#define REG_EFUSE_CTRL			0x0030
#define REG_EFUSE_TEST			0x0034
#define REG_HSIMR			0x0058
#define REG_LDO_SWR_CTRL		0x007c
#define REG_8051FW_CTRL			0x0080
#define  BIT_MCUFWDL_EN			BIT(0)
#define  BIT_MCUFWDL_RDY		BIT(1)
#define  BIT_FWDL_CHK_RPT		BIT(2)
#define  BIT_WINTINI_RDY		BIT(6)
#define  BIT_MCUFW_RAM_SEL		BIT(7)
#define REG_AFE_CTRL5			0x0094
#define  REF_SEL_SHIFT			25
#define  REF_SEL_MASK			(0xfu << REF_SEL_SHIFT)
#define REG_HIMR0			0x00b0
#define REG_HISR0			0x00b4
#define REG_HIMR1			0x00b8
#define REG_HISR1			0x00bc
#define  BIT_ROK_MSK			BIT(0)
#define  BIT_RDU_MSK			BIT(1)
#define  BIT_VODOK_MSK			BIT(2)
#define  BIT_VIDOK_MSK			BIT(3)
#define  BIT_BEDOK_MSK			BIT(4)
#define  BIT_BKDOK_MSK			BIT(5)
#define  BIT_MGTDOK_MSK			BIT(6)
#define  BIT_HIGHDOK_MSK		BIT(7)
#define  BIT_C2HCMD_MSK			BIT(10)
#define  BIT_HISR1_IND_MSK		BIT(11)
#define  BIT_TXBCN0OK_MSK		BIT(25)
#define  BIT_TXBCN0ERR_MSK		BIT(26)
/* REG_HIMR1 (0x00b8) / REG_HISR1 (0x00bc) error interrupt bits (88XX / 8192E). */
#define  BIT_FOVW_MSK			BIT(8)
#define  BIT_TXFOVW_MSK			BIT(9)
#define  BIT_RXERR_MSK			BIT(10)
#define  BIT_TXERR_MSK			BIT(11)
#define REG_PMC_DBG_CTRL2		0x00cc
#define REG_EFUSE_ACCESS		0x00cf
#define REG_SYS_CFG1			0x00f0
#define REG_SYS_CFG2			0x00fc

/* MAC / LLT / TRXDMA */
#define REG_CR				0x0100
#define  CR_TRX_ENABLE_BITS		0x00ffu
#define  CR_MSR_P0_MASK			(0x3u << 16)
#define  CR_MSR_P0_SHIFT		16
#define  CR_MSR_P1_MASK			(0x3u << 18)
#define  CR_MSR_P1_SHIFT		18
#define  MSR_NOLINK			0x0u
#define  MSR_ADHOC			0x1u
#define  MSR_INFRA			0x2u
#define  MSR_AP				0x3u
#define  BIT_ENSWBCN			BIT(8)
#define  BIT_MAC_SEC_EN			BIT(9)
#define REG_TXDMA_PQ_MAP		0x010c
#define REG_TRXFF_BNDY			0x0114
#define REG_C2HEVT			0x01a0
#define REG_RQPN_CTRL_HLPQ		0x0200
#define REG_DWBCN0_CTRL			0x0208
#define REG_RQPN_NPQ			0x0214
#define REG_AUTO_LLT			0x0224
#define REG_DWBCN1_CTRL			0x0228

/* PCIe BD / DMA */
#define REG_PCIE_CTRL			0x0300
#define  BIT_RXTAG_MODE			BIT(15)
#define  BIT_STOP_BCNQ			BIT(14)
#define  PCIE_MAX_TXDMA_SHIFT		24
#define  PCIE_MAX_RXDMA_SHIFT		28
#define REG_INT_MIG			0x0304
#define REG_BCNQ_TXBD_DESA		0x0308
#define REG_MGQ_TXBD_DESA		0x0310
#define REG_VOQ_TXBD_DESA		0x0318
#define REG_VIQ_TXBD_DESA		0x0320
#define REG_BEQ_TXBD_DESA		0x0328
#define REG_BKQ_TXBD_DESA		0x0330
#define REG_RXQ_RXBD_DESA		0x0338
#define REG_HI0Q_TXBD_DESA		0x0340
#define REG_MGQ_TXBD_NUM		0x0380
#define REG_RX_RXBD_NUM			0x0382
#define REG_VOQ_TXBD_NUM		0x0384
#define REG_VIQ_TXBD_NUM		0x0386
#define REG_BEQ_TXBD_NUM		0x0388
#define REG_BKQ_TXBD_NUM		0x038a
#define REG_HI0Q_TXBD_NUM		0x038c
#define REG_BD_RWPTR_CLR		0x039c
#define REG_TXDMA_STOP_HIMR_92F		REG_BD_RWPTR_CLR
#define REG_VOQ_TXBD_IDX		0x03a0
#define REG_VIQ_TXBD_IDX		0x03a4
#define REG_BEQ_TXBD_IDX		0x03a8
#define REG_BKQ_TXBD_IDX		0x03ac
#define REG_MGQ_TXBD_IDX		0x03b0
#define REG_RXQ_RXBD_IDX		0x03b4
#define REG_HI0Q_TXBD_IDX		0x03b8
#define REG_PCIE_CTRL2			0x03db
#define  BIT_DIS_RXDMA_PRE		BIT(6)
#define  BIT_DIS_TXDMA_PRE		BIT(7)
#define REG_PCIE_MULTI_TAG		0x03fc

/* MAC protocol / EDCA / Beacon */
#define REG_FWHW_TXQ_CTRL		0x0420
#define  FWHW_TXQ_CTRL_AMPDU_RETRY	BIT(7)
#define  FWHW_TXQ_CTRL_TXQ_RPT_EN	0x1fu /* byte 0x0421 [4:0]: EN_QUEUE_RPT for VO/VI/BE/BK/MGQ */
#define  FWHW_TXQ_CTRL_BCN_RPT_BIT	BIT(15)
#define REG_BCNQ_BDNY			0x0424
#define REG_MGQ_BDNY			0x0425
#define REG_SPEC_SIFS			0x0428
#define REG_RETRY_LIMIT			0x042a
#define REG_RRSR			0x0440
#define REG_AMPDU_MAX_TIME		0x0456
#define REG_BCNQ1_BDNY			0x0457
#define REG_AMPDU_MAX_LENGTH		0x0458
/* 88XX/8192F TX-report FIFO pointers/thresholds (not legacy 8723B enable at 0x04ec). */
#define REG_TXRPT_CTRL			0x047c
#define REG_DATA_SC			0x0483
#define  DATA_SC_TXSC_20M_MASK		0x0fu
#define  DATA_SC_TXSC_40M_SHIFT		4
#define REG_MAX_AGGR_NUM		0x04ca
#define REG_PTCL_TX_RPT			0x04f0
#define REG_BCNTCFG			0x0510
#define REG_SIFS			0x0514
#define REG_SLOT			0x051b
#define REG_TXPAUSE			0x0522
#define REG_TBTT_PROHIBIT		0x0540
#define REG_BCN_CTRL			0x0550
#define REG_BCN_CTRL_1			0x0551
#define  BIT_EN_TXBCN_RPT		BIT(2)
#define  BIT_EN_BCN_FUNCTION		BIT(3)
#define  BIT_DIS_TSF_UDT		BIT(4)
#define  BIT_DIS_RX_BSSID_FIT		BIT(6)
#define REG_DUAL_TSF_RST		0x0553
#define REG_MBSSID_BCN_SPACE		0x0554
#define REG_DRVERLYINT			0x0558
#define REG_BCNDMATIM			0x0559
#define REG_ATIMWND			0x055a
#define REG_USTIME_TSF			0x055c
#define REG_BCN_MAX_ERR			0x055d
#define REG_TSFTR			0x0560
#define REG_TSFTR1			0x0568

/* WMAC / Filters / Identity */
#define REG_TCR				0x0604
#define REG_RCR				0x0608
#define  BIT_AAP			BIT(0)
#define  BIT_APM			BIT(1)
#define  BIT_AM				BIT(2)
#define  BIT_AB				BIT(3)
#define  BIT_APWRMGT			BIT(5)
#define  BIT_CBSSID_DATA		BIT(6)
#define  BIT_CBSSID_BCN			BIT(7)
#define  BIT_ACRC32			BIT(8)
#define  BIT_AICV			BIT(9)
#define  BIT_ADF			BIT(11)
#define  BIT_ACF			BIT(12)
#define  BIT_AMF			BIT(13)
#define  BIT_HTC_LOC_CTRL		BIT(14)
#define  BIT_ENMBID			BIT(24)
#define  BIT_APP_PHYSTS			BIT(28)
#define  BIT_APP_ICV			BIT(29)
#define  BIT_APP_MIC			BIT(30)
#define  BIT_APP_FCS			BIT(31)
#define REG_RX_DRVINFO_SZ		0x060f
#define REG_MACID			0x0610
#define REG_BSSID			0x0618
#define REG_MBIDCAMCFG_1		0x0628
#define REG_MBIDCAMCFG_2		0x062c
#define REG_USTIME_EDCA			0x0638
#define REG_EIFS			0x0642
#define REG_WMAC_TRXPTCL_CTL		0x0668
#define  BIT_WMAC_TRXPTCL_RFMOD_40M	BIT(7)
#define  BIT_WMAC_TRXPTCL_RFMOD_80M	BIT(8)
#define  WMAC_TRXPTCL_RFMOD_MASK	(BIT_WMAC_TRXPTCL_RFMOD_40M | BIT_WMAC_TRXPTCL_RFMOD_80M)
#define REG_SECCFG			0x0680
#define REG_RXFLTMAP0			0x06a0
#define REG_RXFLTMAP1			0x06a2
#define REG_RXFLTMAP			0x06a4
#define REG_MACID1			0x0700
#define REG_BSSID1			0x0708

/* BB TXAGC N-series registers */
#define REG_BB_TXAGC_B_RATE18_06_N	0x0830
#define REG_BB_TXAGC_B_RATE54_24_N	0x0834
#define REG_BB_TXAGC_B_CCK5_1_N		0x0838
#define REG_BB_TXAGC_B_MCS03_MCS00_N	0x083c
#define REG_BB_TXAGC_B_MCS07_MCS04_N	0x0848
#define REG_BB_TXAGC_B_MCS11_MCS08_N	0x084c
#define REG_BB_TXAGC_B_MCS15_MCS12_N	0x0868
#define REG_BB_TXAGC_A_CCK11_2_B_CCK11_N 0x086c
#define REG_BB_TXAGC_A_RATE18_06_N	0x0e00
#define REG_BB_TXAGC_A_RATE54_24_N	0x0e04
#define REG_BB_TXAGC_A_CCK1_N		0x0e08
#define REG_BB_TXAGC_A_MCS03_MCS00_N	0x0e10
#define REG_BB_TXAGC_A_MCS07_MCS04_N	0x0e14
#define REG_BB_TXAGC_A_MCS11_MCS08_N	0x0e18
#define REG_BB_TXAGC_A_MCS15_MCS12_N	0x0e1c

/* Baseband / HSSI / LSSI registers */
#define REG_FPGA0_RFMOD			0x0800
#define REG_FPGA0_TXINFO		0x0804
#define REG_FPGA0_XA_HSSI_PARA2		0x0824
#define REG_FPGA0_XB_HSSI_PARA2		0x082c
#define REG_FPGA0_XA_LSSI_PARA		0x0840
#define REG_FPGA0_XB_LSSI_PARA		0x0844
#define REG_OFDM0_AGC_RSSI_A		0x0c50
#define REG_OFDM0_AGC_RSSI_B		0x0c58
#define REG_CSI_MASK_ENABLE		0x0d2c

#define FW_START_ADDR_92F		0x4000
#define FW_PAGE_SIZE			0x1000
#define FW_HDR_SIZE			32

#define RTL92FE_TXDESC_SIZE		40
#define RTL92FE_RXDESC_SIZE		24
#define RTL92FE_PSTX_PAGE_SIZE		256

/* 88XX TXBD / RXBD descriptors */
struct rtl92fe_txbd_ele {
	__le32 dword0;
	__le32 dword1;
} __packed;

struct rtl92fe_txbd {
	struct rtl92fe_txbd_ele ele[4];
} __packed;

struct rtl92fe_rxbd {
	__le32 dword0;
	__le32 dword1;
} __packed;

struct rtl92fe_tx_desc {
	__le32 dw[10];
} __packed;

/* TX Descriptor QSEL encodings (88XX) */
#define TXDESC_QSEL_TID0		0
#define TXDESC_QSEL_TID1		1
#define TXDESC_QSEL_TID2		2
#define TXDESC_QSEL_TID3		3
#define TXDESC_QSEL_TID4		4
#define TXDESC_QSEL_TID5		5
#define TXDESC_QSEL_TID6		6
#define TXDESC_QSEL_TID7		7
#define TXDESC_QSEL_BCN			16
#define TXDESC_QSEL_HIGH		17
#define TXDESC_QSEL_MGT			18

/* TX Descriptor dword 2/3/4/5/6 fields (88XX / 8192F 40-byte). */
#define TX_DW2_SPE_RPT			BIT(19)
#define TX_DW3_USERATE			BIT(8)
#define TX_DW3_DISRTSFB			BIT(9)
#define TX_DW3_DISDATAFB		BIT(10)
#define TX_DW3_RTSEN			BIT(12)
#define TX_DW3_MAX_AGG_SHIFT		17
#define TX_DW4_RATE_MASK		0x7fu
#define TX_DW4_DATA_RATE_FB_SHIFT	8
#define TX_DW4_DATA_RATE_FB_MAX		0x1fu
#define TX_DW4_RTS_RATE_FB_SHIFT	13
#define TX_DW4_RTS_RATE_FB_MAX		0x0fu
#define TX_DW4_RETRY_LIMIT_EN		BIT(17)
#define TX_DW4_RETRY_LIMIT_SHIFT	18
#define TX_DW4_RTS_RATE_SHIFT		24
#define TX_DW5_DATA_SC_MASK		0x0fu
#define TX_DW5_DATA_SHORT		BIT(4)
#define TX_DW5_DATA_BW_SHIFT		5
#define TX_DW5_DATA_BW_40M		(1u << TX_DW5_DATA_BW_SHIFT)
#define TX_DW5_DATA_STBC_SHIFT		8
#define TX_DW5_TX_ANT_SHIFT		24
#define TX_DW6_SW_DEFINE_MASK		0xfffu
#define TX_DW6_SW_DEFINE_SHIFT		0
#define TX_DW6_SW_DEFINE_CCX_MASK	0xffu

/* TX_DW5_DATA_SC values from HalComTXDesc.h (note: 8192cd txsc_20 uses 1=upper, 2=lower). */
#define TX_DATASC_DONT_CARE		0u
#define TX_DATASC_UPPER			1u
#define TX_DATASC_LOWER			2u
#define TX_DATASC_DUPLICATE		3u

/* RX Descriptor dword 2 C2H packet indicator and 88XX C2H event IDs. */
#define RX_DW2_C2HPKT			BIT(28)
#define RTL92FE_C2H_MAX_LEN		256u
#define C2H_88XX_TX_REPORT		0x03u
#define C2H_88XX_TX_RATE		0x04u
#define C2H_88XX_TX_RETRY		0x0du
#define C2H_88XX_EXTEND_IND		0xffu
#define EXTEND_C2H_88XX_CCX_RPT		0x0fu
#define C2H_TX_RATE_PKT_MIN_LEN		14u
#define C2H_TX_RETRY_PKT_MIN_LEN	11u
#define C2H_CCX_RPT_PKT_LEN		20u

enum rtl92fe_hw_rate {
	HW_RATE_1M = 0x00,
	HW_RATE_2M = 0x01,
	HW_RATE_5_5M = 0x02,
	HW_RATE_11M = 0x03,
	HW_RATE_6M = 0x04,
	HW_RATE_9M = 0x05,
	HW_RATE_12M = 0x06,
	HW_RATE_18M = 0x07,
	HW_RATE_24M = 0x08,
	HW_RATE_36M = 0x09,
	HW_RATE_48M = 0x0a,
	HW_RATE_54M = 0x0b,
	HW_RATE_MCS0 = 0x0c,
	HW_RATE_MCS7 = 0x13,
	HW_RATE_MCS8 = 0x14,
	HW_RATE_MCS15 = 0x1b,
};

#endif /* _RTL8192FE_REG_H */
