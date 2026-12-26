// SPDX-License-Identifier: GPL-2.0-only
/*
 * Realtek RTL9603CVD / RTL9601D-VD (chip id 0x96032000) PON & EPON driver.
 *
 * Phase 2b/2d/v24 support for DIGISOL DG-GR6011:
 *   - Keeps the optical transmitter strictly OFF by default (TX_DISABLE_OPTIC
 *     asserted, BURST_OE=0, CFG_FRC_TX_DISABLE_OPTIC=2'b11, FORCE_BEN=1).
 *   - Laser TX is only enabled via explicit opt-in (debugfs "enable" or
 *     /dev/pon0epon IOC_LASER_SET with RTL9603D_EPON_LASER_MAGIC).
 *   - Exposes /dev/pon0epon misc char dev for oamd (OAM 0x8809/0x03 RX/TX,
 *     link events, LLID/FEC/churn/OAM/TX_POWER/LASER/MIB ioctls).
 *   - Runs a periodic LLID0 / EPON_INTR / LOS / 2s CDR-reset watcher work item
 *     and gates PBO upstream data flows (PON_SIDVALID bits 0..7) on LLID0.
 *   - Preserves all live-verified v22/v23 SerDes & MAC init values verbatim.
 */

#include <linux/atomic.h>
#include <linux/debugfs.h>
#include <linux/delay.h>
#include <linux/etherdevice.h>
#include <linux/fs.h>
#include <linux/gpio/consumer.h>
#include <linux/if_ether.h>
#include <linux/io.h>
#include <linux/iopoll.h>
#include <linux/jiffies.h>
#include <linux/kstrtox.h>
#include <linux/ktime.h>
#include <linux/log2.h>
#include <linux/mfd/syscon.h>
#include <linux/miscdevice.h>
#include <linux/mod_devicetable.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/netdevice.h>
#include <linux/of_reserved_mem.h>
#include <linux/platform_device.h>
#include <linux/poll.h>
#include <linux/pon.h>
#include <linux/random.h>
#include <linux/regmap.h>
#include <linux/rtl960x_pon_rx.h>
#include <linux/seq_file.h>
#include <linux/skbuff.h>
#include <linux/slab.h>
#include <linux/spinlock.h>
#include <linux/string.h>
#include <linux/uaccess.h>
#include <linux/wait.h>
#include <linux/workqueue.h>
#include <net/net_namespace.h>
#include <uapi/linux/rtl9603d_epon.h>

#include "rtl9603d-pon-regs.h"

#define EPON_RX_RING_SLOTS	16U
#define EPON_WATCH_FAST_MS	200U
#define EPON_WATCH_IDLE_MS	1000U
#define EPON_CDR_PERIOD_MS	2000U
#define EPON_WEDGE_CHECK_MS	5000U
#define EPON_WEDGE_STALL_MIN	3U
#define EPON_WEDGE_REG_LOOP_MIN	2U
#define EPON_WEDGE_COOLDOWN_MS	60000U
#define EPON_WEDGE_MAX_REC	5U
#define EPON_TX_SAFETY_MS	1000U
#define EPON_TX_DDM_FAIL_LIMIT	3U
#define EPON_TX_MAX_TEMP_C_DEF	85
#define EPON_TX_MAX_BIAS_MA_DEF	80U
#define EPON_DDM_HWMON_MAX	8
#define EPON_PEND_DEREG		0
#define EPON_PEND_NACK		1
#define OAM_DUMP_SLOTS		8U
#define OAM_DUMP_BYTES		64U

static char *pon_mode = "epon";
module_param(pon_mode, charp, 0444);
static bool epon_auto_init;
module_param(epon_auto_init, bool, 0444);
MODULE_PARM_DESC(epon_auto_init, "Apply EPON SerDes/MAC init on probe (default 0 for RTL9607C bench safety)");
MODULE_PARM_DESC(pon_mode, "Initial PON mode: epon (default) or gpon");

static char *conduit_name = "eth0";
module_param(conduit_name, charp, 0444);
MODULE_PARM_DESC(conduit_name, "DSA conduit netdev for EPON OAM TX (default: eth0)");

static int tx_max_temp_c = EPON_TX_MAX_TEMP_C_DEF;
module_param(tx_max_temp_c, int, 0644);
MODULE_PARM_DESC(tx_max_temp_c, "TX cutoff temperature threshold in degC (default: 85, 0=disabled)");

static unsigned int tx_max_bias_ma = EPON_TX_MAX_BIAS_MA_DEF;
module_param(tx_max_bias_ma, uint, 0644);
MODULE_PARM_DESC(tx_max_bias_ma, "TX cutoff laser bias threshold in mA (default: 80, 0=disabled)");

static unsigned int tx_pulse_timeout_ms;
module_param(tx_pulse_timeout_ms, uint, 0644);
MODULE_PARM_DESC(tx_pulse_timeout_ms, "Optional max continuous TX-ON time in ms before cutoff (default: 0=disabled)");

struct rtl9603d_oam_log_entry {
	u32 seq;
	u32 ts_ms;
	u16 len;
	u16 tag2;
	u8 sid;
	u8 reason;
	u8 valid;
	u8 pad;
	u8 data[OAM_DUMP_BYTES];
};

struct rtl9603d_epon_rx_slot {
	u8 kind;
	u8 idx;
	u8 event;
	u16 len;
	u8 data[RTL9603D_EPON_FRAME_MAX];
};

enum rtl9603d_wedge_action {
	WEDGE_ACT_NONE = 0,
	WEDGE_ACT_RECOVER,
	WEDGE_ACT_EXHAUSTED,
};

struct rtl9603d_pbo_wedge_sample {
	u32 now_ms;
	u32 gate0;
	u32 tx_sid;
	u32 rx_err;
	u32 reg_done;
	bool llid_valid;
	bool oam_up;
};

struct rtl9603d_pbo_wedge {
	bool primed;
	bool has_recovered;
	bool limit_logged;
	u32 last_sample_ms;
	u32 last_recover_ms;
	u32 prev_gate0;
	u32 prev_tx_sid;
	u32 prev_rx_err;
	u32 prev_reg_done;
	u32 stall_samples;
	u32 reg_loop_cnt;
	u32 recoveries;
};

struct rtl9603d_pon {
	struct device *dev;
	struct mutex lock;
	struct regmap *switch_regmap;
	void __iomem *serdes;
	void __iomem *gpon;
	void __iomem *pbo;
	void __iomem *sysctl;
	void __iomem *gpio0;
	struct gpio_desc *tx_disable_gpio;
	struct gpio_desc *tx_power_gpio;
	phys_addr_t pbo_us_phys;
	phys_addr_t pbo_ds_phys;

	bool epon_mode;
	bool laser_on;
	bool laser_auth;
	bool laser_tx_held;
	bool pktbuf_on;
	bool gpon_awake;
	bool pbo_ready;
	bool data_hold;
	bool oam_up;
	bool loopback;
	bool removing;
	int last_los;
	u8 llid_flows;
	u8 epon_mac[ETH_ALEN];

	/* CDR reset watch state (under lock) */
	bool cdr_waiting;
	u32 cdr_since_ms;
	u32 cdr_resets;

	/* Bounded PBO_US wedge auto-recovery state (under lock) */
	struct rtl9603d_pbo_wedge pbo_wedge;

	/* Async flags set by NAPI RX hook */
	unsigned long pending;

	/* Watch, OLT TX-power timer, and TX safety monitor works */
	struct delayed_work epon_work;
	struct delayed_work tx_power_work;
	struct delayed_work tx_safety_work;

	/* Automatic TX-disable safety state */
	bool tx_tripped;
	const char *tx_trip_reason;
	u32 tx_trip_count;
	unsigned long laser_on_since;
	int ddm_hwmon_idx;
	long last_temp_mc;
	long last_bias_ma;
	bool last_temp_valid;
	bool last_bias_valid;
	bool telemetry_fault;
	u32 ddm_fail_cnt;

	/* Diagnostics counters */
	atomic_t cnt_oam_rx;
	atomic_t cnt_oam_rx_drop;
	atomic_t cnt_oam_tx;
	atomic_t cnt_oam_tx_drop;
	atomic_t cnt_gate_rx;
	u32 cnt_reg_done;
	u32 cnt_dereg;
	u32 cnt_refused;

	/* Misc char device /dev/pon0epon & RX ring */
	struct miscdevice miscdev;
	bool misc_registered;
	atomic_t dev_open;
	spinlock_t rx_lock;
	wait_queue_head_t rx_wq;
	struct rtl9603d_epon_rx_slot rx_ring[EPON_RX_RING_SLOTS];
	u8 tx_buf[RTL9603D_EPON_HDR_LEN + RTL9603D_EPON_FRAME_MAX];
	unsigned int rx_head;
	unsigned int rx_tail;

	/* OAM frame capture ring (last 8 RX + 8 TX) & runtime TX tag tuning */
	spinlock_t oam_log_lock;
	struct rtl9603d_oam_log_entry oam_rx_log[OAM_DUMP_SLOTS];
	struct rtl9603d_oam_log_entry oam_tx_log[OAM_DUMP_SLOTS];
	u32 oam_rx_seq;
	u32 oam_tx_seq;
	u32 oam_rx_valid;
	u32 oam_tx_valid;
	u16 oam_tx_tag2;
	int oam_tx_sid_override;	/* -1: auto rtl9603d_epon_oam_flow(idx) */

	/* Legacy bring-up debug info */
	u32 pre_onu_ctrl;
	u32 pre_ds_los;
	u32 post_onu_ctrl;
	u32 post_ds_los;
	u32 gpon_rev;
	u32 gpon_selftest;
	struct pon_omci_port *omci;
	struct pon_device *pondev;
	struct dentry *dbg_dir;
};

/*
 * Drive the board's hard TX_DISABLE line (SoC gpio0-2, active-high = laser OFF).
 * On RTL9603CVD, IO_GPIO_EN is at switch offset 0x00003c (stock REG[20]); ensure
 * BIT(2) is set so pin 2 is routed to the GPIO controller rather than floating
 * high on the un-muxed pad.
 */
static void rtl9603d_tx_disable_gpio_set(struct rtl9603d_pon *p, bool disable)
{
	const u32 bit = BIT(RTL9603D_TX_DIS_GPIO_PIN);

	regmap_update_bits(p->switch_regmap, RTL9603D_IO_GPIO_EN, bit, bit);

	if (p->tx_disable_gpio) {
		gpiod_set_value(p->tx_disable_gpio, disable ? 1 : 0);
		return;
	}

	if (p->gpio0) {
		u32 dat = readl(p->gpio0 + RTL9603D_GPIO_DAT);
		u32 dir = readl(p->gpio0 + RTL9603D_GPIO_DIR);

		dat = disable ? (dat | bit) : (dat & ~bit);
		writel(dat, p->gpio0 + RTL9603D_GPIO_DAT);
		writel(dir | bit, p->gpio0 + RTL9603D_GPIO_DIR);
	}
}

static void rtl9603d_tx_pwr_gpio_set(struct rtl9603d_pon *p, bool enable)
{
	const u32 bit = BIT(RTL9603D_TX_PWR_GPIO_PIN);

	if (!p->tx_power_gpio)
		return;

	regmap_update_bits(p->switch_regmap, RTL9603D_IO_GPIO_EN, bit, bit);
	/* Active-low DT binding: logical 1 = physical LOW (TX power ON). */
	gpiod_set_value(p->tx_power_gpio, enable ? 1 : 0);
}

static inline void sds_keep_laser_off(struct rtl9603d_pon *p)
{
	u32 v;

	rtl9603d_tx_disable_gpio_set(p, true);
	rtl9603d_tx_pwr_gpio_set(p, false);

	v = readl(p->serdes + RTL9603D_WSDS_DIG_18);
	v &= ~(RTL9603D_WSDS_DIG_18_BURST_OE |
	       RTL9603D_WSDS_DIG_18_TX_DIS_OPTIC_OE |
	       RTL9603D_WSDS_DIG_18_FRC_TX_DIS_INV |
	       RTL9603D_WSDS_DIG_18_FRC_TX_DIS_MASK);
	/* Force TX_DISABLE_OPTIC = 1 (CFG_FRC_TX_DISABLE_OPTIC = 2'b11). */
	v |= RTL9603D_WSDS_DIG_18_FRC_TX_DIS_OFF;
	writel(v, p->serdes + RTL9603D_WSDS_DIG_18);

	writel(RTL9603D_WSDS_FORCE_BEN_MODE, p->serdes + RTL9603D_WSDS_FORCE_BEN);
	p->laser_on = false;
}

static unsigned int rtl9603d_tx_safety_delay_ms(void)
{
	if (tx_pulse_timeout_ms > 0)
		return clamp_t(unsigned int, tx_pulse_timeout_ms,
			       50U, EPON_TX_SAFETY_MS);
	return EPON_TX_SAFETY_MS;
}

static inline void sds_enable_laser(struct rtl9603d_pon *p)
{
	u32 v;

	/* Enable optional active-low TX power rail while TX_DISABLE is still HIGH. */
	rtl9603d_tx_pwr_gpio_set(p, true);

	writel(0, p->serdes + RTL9603D_WSDS_FORCE_BEN);

	v = readl(p->serdes + RTL9603D_WSDS_DIG_18);
	/* TX_DISABLE_OPTIC_OE=1, BEN_OE=1, EPON LOS sel=1, force TX_DISABLE=0 (2'b10). */
	v &= ~(RTL9603D_WSDS_DIG_18_FRC_TX_DIS_INV |
	       RTL9603D_WSDS_DIG_18_FRC_TX_DIS_MASK);
	v |= RTL9603D_WSDS_DIG_18_OPTIC_LOS_SEL_EPON |
	     RTL9603D_WSDS_DIG_18_BURST_OE |
	     RTL9603D_WSDS_DIG_18_TX_DIS_OPTIC_OE |
	     RTL9603D_WSDS_DIG_18_FRC_TX_DIS_ON;
	writel(v, p->serdes + RTL9603D_WSDS_DIG_18);

	/* Release hard TX_DISABLE (gpio0-2 LOW) last, only on explicit opt-in. */
	rtl9603d_tx_disable_gpio_set(p, false);
	p->laser_on = true;
	p->laser_on_since = jiffies;
	mod_delayed_work(system_wq, &p->tx_safety_work,
			 msecs_to_jiffies(rtl9603d_tx_safety_delay_ms()));
}

static int rtl9603d_sysfs_read_str(const char *path, char *buf, size_t len)
{
	struct file *f;
	loff_t pos = 0;
	ssize_t n;

	if (!len)
		return -EINVAL;
	f = filp_open(path, O_RDONLY, 0);
	if (IS_ERR(f))
		return PTR_ERR(f);
	n = kernel_read(f, buf, len - 1, &pos);
	filp_close(f, NULL);
	if (n < 0)
		return (int)n;
	buf[n] = '\0';
	return 0;
}

static int rtl9603d_sysfs_read_long(const char *path, long *out)
{
	char buf[32];
	int err;

	err = rtl9603d_sysfs_read_str(path, buf, sizeof(buf));
	if (err)
		return err;
	return kstrtol(strim(buf), 10, out);
}

static int rtl9603d_find_gn25l95_hwmon(struct rtl9603d_pon *p)
{
	char path[48], name[32];
	int i, cached = READ_ONCE(p->ddm_hwmon_idx);

	if (cached >= 0) {
		scnprintf(path, sizeof(path), "/sys/class/hwmon/hwmon%d/name", cached);
		if (!rtl9603d_sysfs_read_str(path, name, sizeof(name)) &&
		    sysfs_streq(name, "gn25l95"))
			return cached;
	}
	for (i = 0; i < EPON_DDM_HWMON_MAX; i++) {
		scnprintf(path, sizeof(path), "/sys/class/hwmon/hwmon%d/name", i);
		if (!rtl9603d_sysfs_read_str(path, name, sizeof(name)) &&
		    sysfs_streq(name, "gn25l95")) {
			WRITE_ONCE(p->ddm_hwmon_idx, i);
			return i;
		}
	}
	WRITE_ONCE(p->ddm_hwmon_idx, -1);
	return -ENODEV;
}

static void rtl9603d_sample_ddm(struct rtl9603d_pon *p,
				long *temp_mc, bool *t_ok,
				long *bias_ma, bool *b_ok)
{
	char path[64];
	int idx = rtl9603d_find_gn25l95_hwmon(p);

	*t_ok = false;
	*b_ok = false;
	if (idx < 0)
		return;
	scnprintf(path, sizeof(path), "/sys/class/hwmon/hwmon%d/temp1_input", idx);
	if (!rtl9603d_sysfs_read_long(path, temp_mc))
		*t_ok = true;
	scnprintf(path, sizeof(path), "/sys/class/hwmon/hwmon%d/curr1_input", idx);
	if (!rtl9603d_sysfs_read_long(path, bias_ma))
		*b_ok = true;
}

static const char *rtl9603d_ddm_temp_fault(long temp_mc, bool t_ok,
					   bool *telemetry_err)
{
	if (tx_max_temp_c < 0)
		return "thermal_config_invalid";
	if (tx_max_temp_c == 0)
		return NULL;
	if (!t_ok) {
		*telemetry_err = true;
		return "telemetry_temp_unavailable";
	}
	if ((s64)temp_mc >= (s64)tx_max_temp_c * 1000LL)
		return "thermal_alarm";
	return NULL;
}

static const char *rtl9603d_ddm_bias_fault(long bias_ma, bool b_ok,
					   bool *telemetry_err)
{
	if (tx_max_bias_ma == 0)
		return NULL;
	if (!b_ok) {
		*telemetry_err = true;
		return "telemetry_bias_unavailable";
	}
	if ((s64)bias_ma >= (s64)tx_max_bias_ma)
		return "bias_overcurrent";
	return NULL;
}

static const char *rtl9603d_ddm_fault_reason(long temp_mc, bool t_ok,
					     long bias_ma, bool b_ok,
					     bool *telemetry_err)
{
	bool t_err = false, b_err = false;
	const char *t_fault = rtl9603d_ddm_temp_fault(temp_mc, t_ok, &t_err);
	const char *b_fault = rtl9603d_ddm_bias_fault(bias_ma, b_ok, &b_err);

	*telemetry_err = t_err || b_err;
	if (t_fault && !t_err)
		return t_fault;
	if (b_fault && !b_err)
		return b_fault;
	if (t_err)
		return b_err ? "telemetry_unavailable" : t_fault;
	return b_fault;
}

static void rtl9603d_ddm_store_sample(struct rtl9603d_pon *p,
				      long temp_mc, bool t_ok,
				      long bias_ma, bool b_ok)
{
	p->last_temp_mc = temp_mc;
	p->last_temp_valid = t_ok;
	p->last_bias_ma = bias_ma;
	p->last_bias_valid = b_ok;
}

static const char *rtl9603d_check_ddm_before_enable(struct rtl9603d_pon *p,
						    bool *telemetry_err)
{
	long temp_mc = 0, bias_ma = 0;
	bool t_ok = false, b_ok = false;

	rtl9603d_sample_ddm(p, &temp_mc, &t_ok, &bias_ma, &b_ok);
	mutex_lock(&p->lock);
	rtl9603d_ddm_store_sample(p, temp_mc, t_ok, bias_ma, b_ok);
	mutex_unlock(&p->lock);
	return rtl9603d_ddm_fault_reason(temp_mc, t_ok, bias_ma, b_ok,
					 telemetry_err);
}

static void rtl9603d_tx_safety_cutoff(struct rtl9603d_pon *p, const char *reason)
{
	cancel_delayed_work(&p->tx_power_work);
	cancel_delayed_work(&p->tx_safety_work);
	sds_keep_laser_off(p);
	p->laser_auth = false;
	p->laser_tx_held = false;
	p->tx_tripped = true;
	p->tx_trip_reason = reason;
	p->tx_trip_count++;
	dev_err(p->dev, "TX safety cutoff (%s): laser forced OFF (trips=%u)\n",
		reason, p->tx_trip_count);
}

static void rtl9603d_tx_safety_clear(struct rtl9603d_pon *p)
{
	p->tx_tripped = false;
	p->tx_trip_reason = "none";
	p->telemetry_fault = false;
	p->ddm_fail_cnt = 0;
}

static bool rtl9603d_tx_safety_step(struct rtl9603d_pon *p,
				    const char *fault, bool telemetry_err)
{
	if (fault && !telemetry_err) {
		rtl9603d_tx_safety_cutoff(p, fault);
		return false;
	}
	if (fault) {
		p->telemetry_fault = true;
		if (p->ddm_fail_cnt < EPON_TX_DDM_FAIL_LIMIT)
			p->ddm_fail_cnt++;
		if (p->ddm_fail_cnt >= EPON_TX_DDM_FAIL_LIMIT) {
			rtl9603d_tx_safety_cutoff(p, fault);
			return false;
		}
		dev_warn_ratelimited(p->dev,
				     "TX telemetry fault (%s): %u/%u before cutoff\n",
				     fault, p->ddm_fail_cnt,
				     EPON_TX_DDM_FAIL_LIMIT);
		return true;
	}
	p->ddm_fail_cnt = 0;
	p->telemetry_fault = false;
	return true;
}

static bool rtl9603d_tx_pulse_expired(const struct rtl9603d_pon *p)
{
	if (!tx_pulse_timeout_ms || !p->laser_on)
		return false;
	return time_after_eq(jiffies,
			     p->laser_on_since + msecs_to_jiffies(tx_pulse_timeout_ms));
}

static void rtl9603d_tx_safety_work_fn(struct work_struct *work)
{
	struct rtl9603d_pon *p = container_of(to_delayed_work(work),
					      struct rtl9603d_pon, tx_safety_work);
	long temp_mc = 0, bias_ma = 0;
	bool t_ok = false, b_ok = false, telemetry_err = false;
	const char *fault;

	rtl9603d_sample_ddm(p, &temp_mc, &t_ok, &bias_ma, &b_ok);
	fault = rtl9603d_ddm_fault_reason(temp_mc, t_ok, bias_ma, b_ok,
					  &telemetry_err);

	mutex_lock(&p->lock);
	rtl9603d_ddm_store_sample(p, temp_mc, t_ok, bias_ma, b_ok);
	if (p->removing || !p->laser_on) {
		mutex_unlock(&p->lock);
		return;
	}
	if (!rtl9603d_tx_safety_step(p, fault, telemetry_err)) {
		mutex_unlock(&p->lock);
		return;
	}
	if (rtl9603d_tx_pulse_expired(p)) {
		rtl9603d_tx_safety_cutoff(p, "pulse_timeout");
		mutex_unlock(&p->lock);
		return;
	}
	schedule_delayed_work(&p->tx_safety_work,
			      msecs_to_jiffies(rtl9603d_tx_safety_delay_ms()));
	mutex_unlock(&p->lock);
}

static void rtl9603d_sw_rmw(struct rtl9603d_pon *p, u32 off, u32 mask, u32 val)
{
	regmap_update_bits(p->switch_regmap, off, mask, val);
}

static void rtl9603d_sds_rmw(struct rtl9603d_pon *p, u32 off, u32 mask, u32 val)
{
	u32 v = readl(p->serdes + off);

	writel((v & ~mask) | (val & mask), p->serdes + off);
}

static void rtl9603d_epon_llid_get(struct rtl9603d_pon *p, unsigned int idx,
				   u8 mac[ETH_ALEN], u16 *llid, bool *valid)
{
	u32 base = RTL9603D_EPON_LLID_ENTRY(idx);
	u32 w0 = 0, w1 = 0, w2 = 0;

	regmap_read(p->switch_regmap, base, &w0);
	regmap_read(p->switch_regmap, base + 4, &w1);
	regmap_read(p->switch_regmap, base + 8, &w2);

	if (mac) {
		mac[0] = (w0 >> 8) & 0xff;
		mac[1] = w0 & 0xff;
		mac[2] = (w1 >> 24) & 0xff;
		mac[3] = (w1 >> 16) & 0xff;
		mac[4] = (w1 >> 8) & 0xff;
		mac[5] = w1 & 0xff;
	}
	if (llid)
		*llid = w2 & RTL9603D_EPON_LLID_W2_LLID;
	if (valid)
		*valid = !!(w2 & RTL9603D_EPON_LLID_W2_VALID);
}

static int rtl9603d_epon_llid_mac_set(struct rtl9603d_pon *p, unsigned int idx,
				      const u8 mac[ETH_ALEN], bool *changed)
{
	u32 base = RTL9603D_EPON_LLID_ENTRY(idx);
	u32 w0 = 0, w1;
	u8 cur[ETH_ALEN];

	if (changed)
		*changed = false;
	if (idx >= RTL9603D_EPON_LLIDS || !is_valid_ether_addr(mac))
		return -EINVAL;
	rtl9603d_epon_llid_get(p, idx, cur, NULL, NULL);
	if (ether_addr_equal(cur, mac)) {
		if (idx == 0)
			ether_addr_copy(p->epon_mac, mac);
		return 0;
	}
	if (changed)
		*changed = true;

	regmap_read(p->switch_regmap, base, &w0);
	w0 = (w0 & ~RTL9603D_EPON_LLID_W0_MAC_HI) |
	     ((u32)mac[0] << 8) | mac[1];
	w1 = ((u32)mac[2] << 24) | ((u32)mac[3] << 16) |
	     ((u32)mac[4] << 8) | mac[5];

	regmap_write(p->switch_regmap, base, w0);
	regmap_write(p->switch_regmap, base + 4, w1);
	if (idx == 0)
		ether_addr_copy(p->epon_mac, mac);
	return 0;
}

static int rtl9603d_epon_any_llid_valid(struct rtl9603d_pon *p)
{
	unsigned int i;

	for (i = 0; i < RTL9603D_EPON_LLIDS; i++) {
		bool valid = false;

		rtl9603d_epon_llid_get(p, i, NULL, NULL, &valid);
		if (valid)
			return 1;
	}
	return 0;
}

static void rtl9603d_pbo_sidvalid_write(struct rtl9603d_pon *p,
					unsigned int sid, bool valid)
{
	u32 off, bit, v;

	off = RTL9603D_PBO_US_SIDVALID + 4U * (sid / 32U);
	bit = BIT(sid % 32U);
	v = readl(p->pbo + off);
	v = valid ? (v | bit) : (v & ~bit);
	writel(v, p->pbo + off);
}

static void rtl9603d_pbo_sidvalid_set(struct rtl9603d_pon *p,
				      unsigned int sid, bool valid)
{
	if (!p->pbo_ready || !p->pbo || sid >= 128U)
		return;
	rtl9603d_pbo_sidvalid_write(p, sid, valid);
	/* RTL9607C SDK: EPON mode mirrors sid < 64 to sid + 64 (0x8100 frames). */
	if (p->epon_mode && sid < 64U)
		rtl9603d_pbo_sidvalid_write(p, sid + 64U, valid);
}

static int rtl9603d_pbo_queue_drain(struct rtl9603d_pon *p, unsigned int q)
{
	u32 cmd, val;

	if (!p->pbo_ready || !p->pbo || q >= 128U)
		return 0;
	cmd = (q << RTL9603D_PBO_DRN_IDX_SHIFT) |
	      RTL9603D_PBO_DRN_QUEUE_MODE |
	      RTL9603D_PBO_DRN_PS;
	writel(cmd, p->pbo + RTL9603D_PBO_US_DRN_CMD);
	return readl_poll_timeout(p->pbo + RTL9603D_PBO_US_DRN_CMD, val,
				  !(val & RTL9603D_PBO_DRN_FLG), 5, 10000);
}

static void rtl9603d_pbo_sid2qid_write(struct rtl9603d_pon *p,
				       unsigned int sid, unsigned int qid)
{
	u32 off, shift, v;

	off = RTL9603D_PBO_US_SID2QID + 4U * (sid / 4U);
	shift = (sid % 4U) * 7U;
	v = readl(p->pbo + off);
	v = (v & ~(0x7fU << shift)) | ((qid & 0x7fU) << shift);
	writel(v, p->pbo + off);
}

static void rtl9603d_pbo_sid2qid_set(struct rtl9603d_pon *p,
				     unsigned int sid, unsigned int qid)
{
	if (!p->pbo_ready || !p->pbo || sid >= RTL9603D_PBO_NUM_QUEUES ||
	    qid >= RTL9603D_PBO_NUM_QUEUES)
		return;
	rtl9603d_pbo_sid2qid_write(p, sid, qid);
	/* RTL9607C SDK: EPON mode mirrors sid < 64 to sid + 64 (0x8100 frames). */
	if (p->epon_mode && sid < 64U)
		rtl9603d_pbo_sid2qid_write(p, sid + 64U, qid);
}

static void rtl9603d_pbo_qmap_set(struct rtl9603d_pon *p,
				  unsigned int tcont, u8 qmask)
{
	if (!p->pbo_ready || !p->pbo || tcont >= RTL9603D_PBO_NUM_TCONTS)
		return;
	writel((u32)qmask, p->pbo + RTL9603D_PBO_US_SCH_QMAP(tcont));
}

static void rtl9603d_pbo_tcont_en_set(struct rtl9603d_pon *p,
				      unsigned int tcont, bool on)
{
	u32 bit, v;

	if (!p->pbo_ready || !p->pbo || tcont >= RTL9603D_PBO_NUM_TCONTS)
		return;
	bit = BIT(tcont);
	v = readl(p->pbo + RTL9603D_PBO_US_TCONT_EN);
	v = on ? (v | bit) : (v & ~bit);
	writel(v, p->pbo + RTL9603D_PBO_US_TCONT_EN);
}

static void rtl9603d_pbo_wfq_weight_set(struct rtl9603d_pon *p,
					unsigned int q, unsigned int weight)
{
	u32 off, shift, v;

	if (!p->pbo_ready || !p->pbo || q >= RTL9603D_PBO_NUM_QUEUES ||
	    weight == 0U || weight > 0x3ffU)
		return;
	off = RTL9603D_PBO_US_WFQ_WEIGHT(q);
	shift = (q % 3U) * 10U;
	v = readl(p->pbo + off);
	v = (v & ~(0x3ffU << shift)) | ((weight & 0x3ffU) << shift);
	writel(v, p->pbo + off);
}

/*
 * Baseline PBO_US scheduler init matching stock dal_rtl9603cvd_ponmac_init
 * (0x801ec34c): disables T-CONTs 0..15, clears QMAPs, sets PON_BW_THRES,
 * PON_SCH_CTRL (PIR_DROP + WFQ_IFG), all 128 queues strict priority with
 * CIR=0 / PIR=0x3ffff / weight=1, and switch PON_TRAP_CFG priority=7.
 */
static void rtl9603d_pbo_us_sched_reset(struct rtl9603d_pon *p)
{
	unsigned int t, q;
	u32 v;

	if (!p->pbo_ready || !p->pbo)
		return;

	writel(RTL9603D_PBO_US_BW_THRES_VAL, p->pbo + RTL9603D_PBO_US_BW_THRES);

	for (t = 0; t < RTL9603D_PBO_NUM_TCONTS; t++) {
		rtl9603d_pbo_tcont_en_set(p, t, false);
		rtl9603d_pbo_qmap_set(p, t, 0);
	}

	v = readl(p->pbo + RTL9603D_PBO_US_SCH_CTRL);
	v |= RTL9603D_PBO_SCH_GEN_PIR_DROP | RTL9603D_PBO_SCH_WFQ_IFG;
	writel(v, p->pbo + RTL9603D_PBO_US_SCH_CTRL);

	/* WFQ_TYPE bit=0 is strict priority (stock xori $a1, 1). */
	for (q = 0; q < RTL9603D_PBO_NUM_QUEUES / 32U; q++)
		writel(0, p->pbo + RTL9603D_PBO_US_WFQ_TYPE(q * 32U));

	for (q = 0; q < RTL9603D_PBO_NUM_QUEUES; q++) {
		writel(0, p->pbo + RTL9603D_PBO_US_CIR_RATE(q));
		writel(RTL9603D_PBO_RATE_MAX, p->pbo + RTL9603D_PBO_US_PIR_RATE(q));
		rtl9603d_pbo_wfq_weight_set(p, q, 1U);
	}

	regmap_update_bits(p->switch_regmap, RTL9603D_PON_TRAP_CFG,
			   RTL9603D_PON_TRAP_OMCI_MPCP_PRIO_MASK, 7U);
}

/*
 * Program LLID0 EPON upstream scheduler (T-CONT 0 = 2 * LLID0, queues 0..7)
 * matching stock dal_rtl9603cvd_epon_init + epon_queueMode_init(1):
 *   - flows 0..7 (data) -> physical queues 0..7 (strict priority)
 *   - flow 8 (OAM) & flow 9 (MPCP) -> queue 7 (strict highest on T-CONT 0)
 *   - PON_DBA_IFG bit 0 = 1, PONIP_DBG_CTRL_US.CFG_US_EP_IPG = 0x0d
 * Drains queues not yet in QMAP[0] before adding them (stock order).
 */
static int rtl9603d_pbo_epon_sched_apply(struct rtl9603d_pon *p, bool enable)
{
	unsigned int q;
	u32 v, old_qmap;
	int err;

	if (!p->pbo_ready || !p->pbo)
		return 0;

	if (!enable) {
		rtl9603d_pbo_tcont_en_set(p, 0, false);
		rtl9603d_pbo_qmap_set(p, 0, 0);
		return 0;
	}

	v = readl(p->pbo + RTL9603D_PBO_US_DBA_IFG);
	writel(v | RTL9603D_PBO_DBA_IFG_EN, p->pbo + RTL9603D_PBO_US_DBA_IFG);

	v = readl(p->pbo + RTL9603D_PBO_US_DBG_CTRL);
	v = (v & ~RTL9603D_PBO_DBG_US_EP_IPG_MASK) |
	    RTL9603D_PBO_DBG_US_EP_IPG_VAL;
	writel(v, p->pbo + RTL9603D_PBO_US_DBG_CTRL);

	old_qmap = readl(p->pbo + RTL9603D_PBO_US_SCH_QMAP(0)) & 0xffU;
	/* Enable T-CONT 0 first when adding queues (matches ponmac_queue_add). */
	rtl9603d_pbo_tcont_en_set(p, 0, true);
	for (q = 0; q < RTL9603D_PBO_TCONT_QUEUES; q++) {
		if (old_qmap & BIT(q))
			continue;
		err = rtl9603d_pbo_queue_drain(p, q);
		if (err) {
			rtl9603d_pbo_tcont_en_set(p, 0, false);
			dev_warn_ratelimited(p->dev,
					     "PBO US init queue %u drain timeout: %d\n",
					     q, err);
			return err;
		}
	}
	for (q = 0; q < RTL9603D_PBO_TCONT_QUEUES; q++) {
		writel(0, p->pbo + RTL9603D_PBO_US_CIR_RATE(q));
		writel(RTL9603D_PBO_RATE_MAX, p->pbo + RTL9603D_PBO_US_PIR_RATE(q));
		rtl9603d_pbo_wfq_weight_set(p, q, 1U);
		rtl9603d_pbo_sid2qid_set(p, q, q);
	}
	writel(readl(p->pbo + RTL9603D_PBO_US_WFQ_TYPE(0)) & ~0xffU,
	       p->pbo + RTL9603D_PBO_US_WFQ_TYPE(0));
	rtl9603d_pbo_qmap_set(p, 0, 0xffU);

	/* Map LLID0 OAM (flow 8) & MPCP (flow 9) to strict-highest queue 7. */
	rtl9603d_pbo_sid2qid_set(p, rtl9603d_epon_oam_flow(0),
				  RTL9603D_EPON_OAM_QUEUE);
	rtl9603d_pbo_sid2qid_set(p, rtl9603d_epon_oam_flow(0) + 1U,
				  RTL9603D_EPON_OAM_QUEUE);
	return 0;
}

static void rtl9603d_epon_llid_flows(struct rtl9603d_pon *p,
				     unsigned int idx, bool on)
{
	unsigned int first, i;

	if (idx >= RTL9603D_EPON_LLIDS || (idx & 1U))
		return;
	first = rtl9603d_epon_data_flow(idx);
	for (i = 0; i < RTL9603D_EPON_LLID_DATA_FLOWS; i++)
		rtl9603d_pbo_sidvalid_set(p, first + i, on);
	if (on)
		p->llid_flows |= (u8)BIT(idx);
	else
		p->llid_flows &= (u8)~BIT(idx);
}

static int rtl9603d_epon_llid_drain_data(struct rtl9603d_pon *p,
					 unsigned int idx)
{
	unsigned int first, i;
	int err;

	if (idx >= RTL9603D_EPON_LLIDS || (idx & 1U))
		return 0;
	first = rtl9603d_epon_data_flow(idx);
	for (i = 0; i < RTL9603D_EPON_LLID_DATA_FLOWS; i++) {
		err = rtl9603d_pbo_queue_drain(p, first + i);
		if (err) {
			dev_warn_ratelimited(p->dev,
					     "PBO US queue %u drain timeout: %d\n",
					     first + i, err);
			return err;
		}
	}
	return 0;
}

static void rtl9603d_epon_llid_write_mac(struct rtl9603d_pon *p,
					 unsigned int idx, u32 base,
					 const u8 mac[ETH_ALEN])
{
	u32 w0 = 0, w1;

	regmap_read(p->switch_regmap, base, &w0);
	w0 = (w0 & ~RTL9603D_EPON_LLID_W0_MAC_HI) |
	     ((u32)mac[0] << 8) | mac[1];
	w1 = ((u32)mac[2] << 24) | ((u32)mac[3] << 16) |
	     ((u32)mac[4] << 8) | mac[5];
	regmap_write(p->switch_regmap, base, w0);
	regmap_write(p->switch_regmap, base + 4, w1);
	if (idx == 0 && is_valid_ether_addr(mac))
		ether_addr_copy(p->epon_mac, mac);
}

static int rtl9603d_epon_llid_set(struct rtl9603d_pon *p, unsigned int idx,
				  bool valid, u16 llid, const u8 mac[ETH_ALEN])
{
	u32 base = RTL9603D_EPON_LLID_ENTRY(idx);
	u32 w2 = 0;
	int err;

	if (idx >= RTL9603D_EPON_LLIDS || llid > RTL9603D_EPON_LLID_NONE)
		return -EINVAL;

	/* Pass 1: update LLID and VALID */
	regmap_read(p->switch_regmap, base + 8, &w2);
	w2 &= ~(RTL9603D_EPON_LLID_W2_LLID | RTL9603D_EPON_LLID_W2_VALID);
	w2 |= (llid & RTL9603D_EPON_LLID_W2_LLID);
	if (valid)
		w2 |= RTL9603D_EPON_LLID_W2_VALID;
	regmap_write(p->switch_regmap, base + 8, w2);

	if (!valid)
		rtl9603d_epon_llid_flows(p, idx, false);

	/* Pass 2: update MAC if supplied */
	if (mac)
		rtl9603d_epon_llid_write_mac(p, idx, base, mac);

	if (!valid && !rtl9603d_epon_any_llid_valid(p)) {
		err = rtl9603d_pbo_queue_drain(p, RTL9603D_EPON_DYING_GASP_FLOW);
		if (err) {
			dev_warn_ratelimited(p->dev,
					     "PBO US dying-gasp queue drain timeout: %d\n",
					     err);
			return err;
		}
	}

	return 0;
}

static void rtl9603d_epon_rx_push(struct rtl9603d_pon *p, u8 kind, u8 idx,
				  u8 event, const void *hdr,
				  const struct sk_buff *skb)
{
	struct rtl9603d_epon_rx_slot *slot;
	unsigned long flags;
	unsigned int next;
	u16 body_len = skb ? (u16)skb->len : 0;
	u16 total = hdr ? (u16)(ETH_HLEN + body_len) : body_len;

	if (total > RTL9603D_EPON_FRAME_MAX) {
		atomic_inc(&p->cnt_oam_rx_drop);
		return;
	}

	spin_lock_irqsave(&p->rx_lock, flags);
	next = (p->rx_head + 1U) % EPON_RX_RING_SLOTS;
	if (next == p->rx_tail) {
		spin_unlock_irqrestore(&p->rx_lock, flags);
		atomic_inc(&p->cnt_oam_rx_drop);
		return;
	}
	slot = &p->rx_ring[p->rx_head];
	slot->kind = kind;
	slot->idx = idx;
	slot->event = event;
	slot->len = total;
	if (hdr) {
		memcpy(slot->data, hdr, ETH_HLEN);
		if (skb && body_len &&
		    skb_copy_bits(skb, 0, slot->data + ETH_HLEN, body_len)) {
			spin_unlock_irqrestore(&p->rx_lock, flags);
			atomic_inc(&p->cnt_oam_rx_drop);
			return;
		}
	}
	p->rx_head = next;
	spin_unlock_irqrestore(&p->rx_lock, flags);

	wake_up_interruptible(&p->rx_wq);
}

static void rtl9603d_epon_event_push(struct rtl9603d_pon *p, u8 idx, u8 event)
{
	rtl9603d_epon_rx_push(p, RTL9603D_EPON_MSG_EVENT, idx, event, NULL, NULL);
}

static void rtl9603d_oam_log_rx(struct rtl9603d_pon *p, const u8 *mac_hdr,
				const struct sk_buff *skb, u8 sid, u8 reason)
{
	struct rtl9603d_oam_log_entry *e;
	unsigned long flags;
	u16 full_len = (u16)(ETH_HLEN + skb->len);
	u16 body_cap = (u16)min_t(u32, skb->len, OAM_DUMP_BYTES - ETH_HLEN);

	spin_lock_irqsave(&p->oam_log_lock, flags);
	e = &p->oam_rx_log[p->oam_rx_seq % OAM_DUMP_SLOTS];
	e->seq = p->oam_rx_seq++;
	if (p->oam_rx_valid < OAM_DUMP_SLOTS)
		p->oam_rx_valid++;
	e->ts_ms = (u32)ktime_to_ms(ktime_get());
	e->len = full_len;
	e->tag2 = 0;
	e->sid = sid;
	e->reason = reason;
	e->valid = 1;
	memset(e->data, 0, sizeof(e->data));
	memcpy(e->data, mac_hdr, ETH_HLEN);
	if (body_cap)
		(void)skb_copy_bits(skb, 0, e->data + ETH_HLEN, body_cap);
	spin_unlock_irqrestore(&p->oam_log_lock, flags);
}

static void rtl9603d_oam_log_tx(struct rtl9603d_pon *p, const u8 *frame,
				u32 flen, u8 sid, u16 tag2)
{
	struct rtl9603d_oam_log_entry *e;
	unsigned long flags;
	u16 cap = (u16)min_t(u32, flen, OAM_DUMP_BYTES);

	spin_lock_irqsave(&p->oam_log_lock, flags);
	e = &p->oam_tx_log[p->oam_tx_seq % OAM_DUMP_SLOTS];
	e->seq = p->oam_tx_seq++;
	if (p->oam_tx_valid < OAM_DUMP_SLOTS)
		p->oam_tx_valid++;
	e->ts_ms = (u32)ktime_to_ms(ktime_get());
	e->len = (u16)min_t(u32, flen, 0xffffU);
	e->tag2 = tag2;
	e->sid = sid;
	e->reason = 0;
	e->valid = 1;
	memset(e->data, 0, sizeof(e->data));
	memcpy(e->data, frame, cap);
	spin_unlock_irqrestore(&p->oam_log_lock, flags);
}

static bool rtl9603d_epon_rx_cb(void *ctx, struct sk_buff *skb,
				u8 src_port, u8 stream_id, u8 reason)
{
	static const u8 mac_control[ETH_ALEN] = {
		0x01, 0x80, 0xc2, 0x00, 0x00, 0x01
	};
	struct rtl9603d_pon *p = ctx;
	const u8 *mac_hdr;
	u16 etype;
	u8 idx;

	(void)reason;
	if (src_port != RTL9603D_PORT_PON || !READ_ONCE(p->epon_mode))
		return false;
	/* After dsa_strip_etype_header(), the stripped 14-byte header sits at skb->data - ETH_HLEN. */
	if (skb_headroom(skb) < ETH_HLEN || skb->len < 4U)
		return false;

	mac_hdr = skb->data - ETH_HLEN;
	etype = ((u16)mac_hdr[12] << 8) | mac_hdr[13];

	/* IEEE 802.3ah Slow Protocols OAM (0x8809, subtype 0x03) */
	if (etype == 0x8809U && skb->data[0] == 0x03U) {
		if (skb->len + ETH_HLEN > RTL9603D_EPON_FRAME_MAX) {
			atomic_inc(&p->cnt_oam_rx_drop);
			return true;
		}
		rtl9603d_oam_log_rx(p, mac_hdr, skb, stream_id, reason);
		idx = stream_id < RTL9603D_EPON_LLIDS ? stream_id : 0U;
		rtl9603d_epon_rx_push(p, RTL9603D_EPON_MSG_OAM_RX, idx, 0,
				      mac_hdr, skb);
		atomic_inc(&p->cnt_oam_rx);
		return true;
	}

	/* IEEE 802.3 MAC Control MPCP (0x8808, opcode 0x0002 GATE / 0x0005 REGISTER) */
	if (etype == 0x8808U && skb->data[0] == 0x00U) {
		u8 op = skb->data[1];

		if (op == 0x02U) {
			atomic_inc(&p->cnt_gate_rx);
			return true;
		}
		if (op == 0x05U && skb->len >= 9U) {
			u8 flags;

			if (skb_copy_bits(skb, 8, &flags, 1))
				return true;
			if (!ether_addr_equal(mac_hdr, mac_control) &&
			    !ether_addr_equal(mac_hdr, p->epon_mac))
				return true;
			if (flags == 0x02U)
				set_bit(EPON_PEND_DEREG, &p->pending);
			else if (flags == 0x04U)
				set_bit(EPON_PEND_NACK, &p->pending);
			else
				return true;
			mod_delayed_work(system_wq, &p->epon_work, 0);
			return true;
		}
	}

	return false;
}

static int rtl9603d_epon_tx_oam(struct rtl9603d_pon *p, u8 idx,
				const u8 *frame, u32 flen)
{
	struct net_device *conduit;
	struct sk_buff *skb;
	__be16 tag16[4];
	u32 pad_len;
	u8 *dst;
	int rc;

	if (idx >= RTL9603D_EPON_LLIDS || flen < RTL9603D_EPON_FRAME_MIN ||
	    flen > RTL9603D_EPON_FRAME_MAX)
		return -EINVAL;
	if (frame[12] != 0x88 || frame[13] != 0x09 || frame[14] != 0x03)
		return -EINVAL;
	if (!READ_ONCE(p->epon_mode))
		return -ENETDOWN;

	conduit = dev_get_by_name(&init_net, conduit_name);
	if (!conduit)
		return -ENODEV;
	if (!netif_running(conduit)) {
		dev_put(conduit);
		return -ENETDOWN;
	}

	pad_len = max_t(u32, flen, ETH_ZLEN);
	skb = alloc_skb(LL_MAX_HEADER + pad_len + RTL9603D_CPUTAG_LEN, GFP_KERNEL);
	if (!skb) {
		dev_put(conduit);
		return -ENOMEM;
	}
	skb_reserve(skb, LL_MAX_HEADER);

	/*
	 * Build 8-byte Realtek protocol-4 CPU tag directly matching tag_rtl8_4ap.c:
	 *   word 0: 0x8899 (ETH_P_REALTEK)
	 *   word 1: proto 0x04 | TX_PORTMASK_LOW = BIT(PORT_PON)
	 *   word 2: PRI_EN=1, PRI=7, KEEP=1, LEARN_DIS=1, PSEL=1, DIRTX=1
	 *   word 3: PON_STREAM_ID = OAM flow of LLID idx (8 for LLID0)
	 */
	{
		u16 tag2 = p->oam_tx_tag2;
		u8 sid = (p->oam_tx_sid_override >= 0) ?
			 (u8)p->oam_tx_sid_override :
			 (u8)rtl9603d_epon_oam_flow(idx);

		tag16[0] = htons(ETH_P_REALTEK);
		tag16[1] = htons((RTL9603D_CPUTAG_PROTO_4 << 8) | BIT(RTL9603D_PORT_PON));
		tag16[2] = htons(tag2);
		tag16[3] = htons(sid & RTL9603D_CPUTAG_W3_PSID_MASK);
		rtl9603d_oam_log_tx(p, frame, flen, sid, tag2);
	}

	dst = skb_put(skb, pad_len + RTL9603D_CPUTAG_LEN);
	memcpy(dst, frame, 2 * ETH_ALEN);
	memcpy(dst + 2 * ETH_ALEN, tag16, RTL9603D_CPUTAG_LEN);
	memcpy(dst + 2 * ETH_ALEN + RTL9603D_CPUTAG_LEN,
	       frame + 2 * ETH_ALEN, flen - 2 * ETH_ALEN);
	if (pad_len > flen)
		memset(dst + flen + RTL9603D_CPUTAG_LEN, 0, pad_len - flen);

	skb_reset_mac_header(skb);
	skb->dev = conduit;
	skb->protocol = htons(ETH_P_REALTEK);
	rc = dev_queue_xmit(skb);
	dev_put(conduit);

	if (net_xmit_eval(rc)) {
		atomic_inc(&p->cnt_oam_tx_drop);
		return -EIO;
	}
	atomic_inc(&p->cnt_oam_tx);
	return 0;
}

static void rtl9603d_cdr_reset(struct rtl9603d_pon *p)
{
	u32 v;

	v = readl(p->serdes + RTL9603D_WSDS_DIG_1D);
	writel(v & ~RTL9603D_WSDS_DIG_1D_CDR_HOLD,
	       p->serdes + RTL9603D_WSDS_DIG_1D);
	usleep_range(1000, 1500);

	v = readl(p->serdes + RTL9603D_SDS_REG0);
	writel(v & ~RTL9603D_SDS_REG0_EN_RX, p->serdes + RTL9603D_SDS_REG0);
	usleep_range(10000, 12000);
	writel(v | RTL9603D_SDS_REG0_EN_RX, p->serdes + RTL9603D_SDS_REG0);
	usleep_range(1000, 1500);

	v = readl(p->serdes + RTL9603D_WSDS_DIG_1D);
	writel(v | RTL9603D_WSDS_DIG_1D_CDR_HOLD,
	       p->serdes + RTL9603D_WSDS_DIG_1D);
}

static void rtl9603d_epon_hw_register(struct rtl9603d_pon *p, unsigned int idx)
{
	u32 v = 0;

	regmap_update_bits(p->switch_regmap, RTL9603D_EPON_RGSTR1,
			   RTL9603D_EPON_RGSTR1_IDX_MASK, idx);
	regmap_read(p->switch_regmap, RTL9603D_EPON_RGSTR2, &v);
	regmap_write(p->switch_regmap, RTL9603D_EPON_RGSTR2, v);
	regmap_update_bits(p->switch_regmap, RTL9603D_EPON_INTR,
			   RTL9603D_EPON_INTR_REG_IMR,
			   RTL9603D_EPON_INTR_REG_IMR);

	if (!rtl9603d_epon_any_llid_valid(p)) {
		regmap_update_bits(p->switch_regmap, RTL9603D_EPON_RGSTR2,
				   RTL9603D_EPON_RGSTR2_REQ, 0);
		udelay(get_random_u8() & 0x3fU);
		rtl9603d_sds_rmw(p, RTL9603D_SDS_REG0,
				 RTL9603D_SDS_REG0_RX_RST_HOLD,
				 RTL9603D_SDS_REG0_RX_RST_HOLD);
		rtl9603d_sds_rmw(p, RTL9603D_WSDS_DIG_00,
				 RTL9603D_WSDS_DIG_00_RX_RSTB, 0);
		rtl9603d_sds_rmw(p, RTL9603D_WSDS_DIG_00,
				 RTL9603D_WSDS_DIG_00_RX_RSTB,
				 RTL9603D_WSDS_DIG_00_RX_RSTB);
		rtl9603d_sds_rmw(p, RTL9603D_SDS_REG0,
				 RTL9603D_SDS_REG0_RX_RST_HOLD, 0);
		regmap_update_bits(p->switch_regmap, RTL9603D_EPON_RDM_SEED,
				   0xffffU, get_random_u16());
		regmap_update_bits(p->switch_regmap, RTL9603D_EPON_DEBUG1,
				   RTL9603D_EPON_DEBUG1_BIT13, 0);
		regmap_update_bits(p->switch_regmap, RTL9603D_EPON_DEBUG1,
				   RTL9603D_EPON_DEBUG1_BIT13,
				   RTL9603D_EPON_DEBUG1_BIT13);
		regmap_update_bits(p->switch_regmap, RTL9603D_EPON_REG_BAK0,
				   RTL9603D_EPON_REG_BAK0_BIT1,
				   RTL9603D_EPON_REG_BAK0_BIT1);
		regmap_update_bits(p->switch_regmap, RTL9603D_EPON_REG_BAK0,
				   RTL9603D_EPON_REG_BAK0_BIT1, 0);
	}
	regmap_update_bits(p->switch_regmap, RTL9603D_EPON_RGSTR2,
			   RTL9603D_EPON_RGSTR2_REQ,
			   RTL9603D_EPON_RGSTR2_REQ);
}

static void rtl9603d_epon_fec_get(struct rtl9603d_pon *p, u32 *us, u32 *ds)
{
	u32 v = 0;

	regmap_read(p->switch_regmap, RTL9603D_EPON_CTRL, &v);
	*us = !!(v & RTL9603D_EPON_FEC_US_EN);
	*ds = !(v & RTL9603D_EPON_FEC_BYPASS);
}

static void rtl9603d_epon_fec_set(struct rtl9603d_pon *p, u32 us, u32 ds)
{
	u32 cur_us = 0, cur_ds = 0;

	rtl9603d_epon_fec_get(p, &cur_us, &cur_ds);
	if (cur_us != us) {
		if (us) {
			if (p->pbo_ready && p->pbo)
				writel(readl(p->pbo + RTL9603D_PBO_US_CTRL) |
				       RTL9603D_PBO_CTL_US_FEC_ON,
				       p->pbo + RTL9603D_PBO_US_CTRL);
			regmap_update_bits(p->switch_regmap, RTL9603D_EPON_CTRL,
					   RTL9603D_EPON_FEC_US_EN,
					   RTL9603D_EPON_FEC_US_EN);
			rtl9603d_sds_rmw(p, RTL9603D_SDS_REG2,
					 RTL9603D_SDS_REG2_FEC_MASK,
					 RTL9603D_SDS_REG2_FEC_MASK);
		} else {
			regmap_update_bits(p->switch_regmap, RTL9603D_EPON_CTRL,
					   RTL9603D_EPON_FEC_US_EN, 0);
			if (p->pbo_ready && p->pbo)
				writel(readl(p->pbo + RTL9603D_PBO_US_CTRL) &
				       ~RTL9603D_PBO_CTL_US_FEC_ON,
				       p->pbo + RTL9603D_PBO_US_CTRL);
			rtl9603d_sds_rmw(p, RTL9603D_SDS_REG2,
					 RTL9603D_SDS_REG2_FEC_MASK, 0);
		}
	}
	if (cur_ds != ds) {
		rtl9603d_sds_rmw(p, RTL9603D_WSDS_DIG_00,
				 RTL9603D_WSDS_DIG_00_RX_RSTB, 0);
		regmap_update_bits(p->switch_regmap, RTL9603D_EPON_CTRL,
				   RTL9603D_EPON_FEC_BYPASS,
				   ds ? 0 : RTL9603D_EPON_FEC_BYPASS);
		rtl9603d_sds_rmw(p, RTL9603D_WSDS_DIG_00,
				 RTL9603D_WSDS_DIG_00_RX_RSTB,
				 RTL9603D_WSDS_DIG_00_RX_RSTB);
		regmap_update_bits(p->switch_regmap, RTL9603D_EPON_TIME_CTRL,
				   RTL9603D_EPON_FEC_DS_OVERHEAD_MASK,
				   ds ? RTL9603D_EPON_FEC_DS_OVERHEAD_ON : 0);
		rtl9603d_sds_rmw(p, RTL9603D_SDS_REG0,
				 RTL9603D_SDS_REG0_RX_RST_HOLD,
				 RTL9603D_SDS_REG0_RX_RST_HOLD);
		rtl9603d_sds_rmw(p, RTL9603D_WSDS_DIG_00,
				 RTL9603D_WSDS_DIG_00_RX_RSTB, 0);
		rtl9603d_sds_rmw(p, RTL9603D_WSDS_DIG_00,
				 RTL9603D_WSDS_DIG_00_RX_RSTB,
				 RTL9603D_WSDS_DIG_00_RX_RSTB);
		rtl9603d_sds_rmw(p, RTL9603D_SDS_REG0,
				 RTL9603D_SDS_REG0_RX_RST_HOLD, 0);
	}
}

static int rtl9603d_epon_oam_hw_up(struct rtl9603d_pon *p)
{
	int err;

	err = regmap_update_bits(p->switch_regmap, RTL9603D_OAM_MUX,
				 RTL9603D_OAM_MUX_PORT(RTL9603D_PORT_PON), 0);
	if (err) {
		p->oam_up = false;
		return err;
	}
	p->oam_up = true;
	return 0;
}

static int rtl9603d_epon_oam_hw_loopback(struct rtl9603d_pon *p, bool on)
{
	u32 val = on ? RTL9603D_OAM_PARSER_LOOPBACK : RTL9603D_OAM_PARSER_FWD;
	int err;

	err = regmap_update_bits(p->switch_regmap, RTL9603D_OAM_PARSER,
				 RTL9603D_OAM_PARSER_MASK(RTL9603D_PORT_PON),
				 val << RTL9603D_OAM_PARSER_SHIFT(RTL9603D_PORT_PON));
	if (err)
		return err;
	p->loopback = on;
	return 0;
}

static void rtl9603d_epon_los_drop_all(struct rtl9603d_pon *p)
{
	unsigned int idx;

	for (idx = 0; idx < RTL9603D_EPON_LLIDS; idx += 2U)
		(void)rtl9603d_epon_llid_set(p, idx, false,
					     RTL9603D_EPON_LLID_NONE, NULL);
}

static void rtl9603d_epon_poll_intr(struct rtl9603d_pon *p)
{
	u32 intr = 0, ack = 0;

	regmap_read(p->switch_regmap, RTL9603D_EPON_INTR, &intr);
	/* Status bits read 0 while pending; write 1 to acknowledge. */
	if (!(intr & RTL9603D_EPON_INTR_REG_IMS)) {
		ack |= RTL9603D_EPON_INTR_REG_IMS;
		intr &= ~RTL9603D_EPON_INTR_REG_IMR;
	}
	if (!(intr & RTL9603D_EPON_INTR_LOS_IMS))
		ack |= RTL9603D_EPON_INTR_LOS_IMS;
	if (!(intr & RTL9603D_EPON_INTR_DRIFT_IMS))
		ack |= RTL9603D_EPON_INTR_DRIFT_IMS;
	if (!(intr & RTL9603D_EPON_INTR_MPCP_TO_IMS))
		ack |= RTL9603D_EPON_INTR_MPCP_TO_IMS;
	if (ack)
		regmap_write(p->switch_regmap, RTL9603D_EPON_INTR, intr | ack);
}

static void rtl9603d_epon_cdr_tick(struct rtl9603d_pon *p, u32 rx)
{
	bool detect = !!(rx & RTL9603D_SDS_EXT_REG29_SIGNAL);
	bool sync = !!(rx & RTL9603D_SDS_EXT_REG29_SYNC_BIT);
	u32 now_ms = (u32)ktime_to_ms(ktime_get());

	if (!detect || sync) {
		p->cdr_waiting = false;
		return;
	}
	if (!p->cdr_waiting) {
		p->cdr_waiting = true;
		p->cdr_since_ms = now_ms;
		return;
	}
	if ((u32)(now_ms - p->cdr_since_ms) < EPON_CDR_PERIOD_MS)
		return;

	rtl9603d_cdr_reset(p);
	p->cdr_since_ms = now_ms;
	p->cdr_resets++;
	if (is_power_of_2(p->cdr_resets))
		dev_info(p->dev, "EPON light without sync: CDR reset #%u (rx_state=0x%03x)\n",
			 p->cdr_resets, rx & 0x1ffU);
}

static int rtl9603d_pbo_sdk_reset(struct rtl9603d_pon *p, bool cold_init);

static void rtl9603d_pbo_wedge_disarm(struct rtl9603d_pbo_wedge *w)
{
	w->primed = false;
	w->stall_samples = 0;
	w->reg_loop_cnt = 0;
}

static void rtl9603d_pbo_wedge_reset(struct rtl9603d_pbo_wedge *w)
{
	rtl9603d_pbo_wedge_disarm(w);
	w->has_recovered = false;
	w->limit_logged = false;
	w->last_recover_ms = 0;
	w->recoveries = 0;
}

static void rtl9603d_pbo_wedge_update_stall(struct rtl9603d_pbo_wedge *w,
					    const struct rtl9603d_pbo_wedge_sample *in)
{
	u32 d_gate = in->gate0 - w->prev_gate0;
	u32 d_tx_sid = in->tx_sid - w->prev_tx_sid;
	u32 d_rx_err = in->rx_err - w->prev_rx_err;
	u32 d_reg = in->reg_done - w->prev_reg_done;
	bool reg_loop;

	if (!d_gate || d_tx_sid) {
		w->stall_samples = 0;
		w->reg_loop_cnt = 0;
		return;
	}
	if (in->oam_up)
		w->reg_loop_cnt = 0;
	else
		w->reg_loop_cnt += d_reg;

	reg_loop = !in->oam_up && w->reg_loop_cnt >= EPON_WEDGE_REG_LOOP_MIN;
	if (d_rx_err || reg_loop)
		w->stall_samples++;
	else
		w->stall_samples = 0;
}

static enum rtl9603d_wedge_action
rtl9603d_pbo_wedge_check_budget(struct rtl9603d_pbo_wedge *w, u32 now_ms)
{
	if (w->has_recovered &&
	    (u32)(now_ms - w->last_recover_ms) < EPON_WEDGE_COOLDOWN_MS)
		return WEDGE_ACT_NONE;
	if (w->recoveries >= EPON_WEDGE_MAX_REC) {
		if (w->limit_logged)
			return WEDGE_ACT_NONE;
		w->limit_logged = true;
		return WEDGE_ACT_EXHAUSTED;
	}
	w->recoveries++;
	w->has_recovered = true;
	w->last_recover_ms = now_ms;
	rtl9603d_pbo_wedge_disarm(w);
	return WEDGE_ACT_RECOVER;
}

static enum rtl9603d_wedge_action
rtl9603d_pbo_wedge_eval(struct rtl9603d_pbo_wedge *w,
			const struct rtl9603d_pbo_wedge_sample *in)
{
	if (!w->primed) {
		w->primed = true;
		w->last_sample_ms = in->now_ms;
		w->prev_gate0 = in->gate0;
		w->prev_tx_sid = in->tx_sid;
		w->prev_rx_err = in->rx_err;
		w->prev_reg_done = in->reg_done;
		return WEDGE_ACT_NONE;
	}
	if ((u32)(in->now_ms - w->last_sample_ms) < EPON_WEDGE_CHECK_MS)
		return WEDGE_ACT_NONE;

	rtl9603d_pbo_wedge_update_stall(w, in);
	w->last_sample_ms = in->now_ms;
	w->prev_gate0 = in->gate0;
	w->prev_tx_sid = in->tx_sid;
	w->prev_rx_err = in->rx_err;
	w->prev_reg_done = in->reg_done;

	if (!in->llid_valid || w->stall_samples < EPON_WEDGE_STALL_MIN)
		return WEDGE_ACT_NONE;
	return rtl9603d_pbo_wedge_check_budget(w, in->now_ms);
}

static bool rtl9603d_pbo_wedge_active(const struct rtl9603d_pon *p, int los)
{
	return !los && p->laser_on && !p->tx_tripped && p->pbo_ready &&
	       p->pbo && !p->data_hold;
}

static void rtl9603d_pbo_wedge_log_and_recover(struct rtl9603d_pon *p,
					       const struct rtl9603d_pbo_wedge_sample *s,
					       u32 gate_d, u32 rx_err_d,
					       u32 reg_loop)
{
	int err;

	dev_warn(p->dev, "PBO_US wedge detected (gate_d=%u tx_sid=%u rx_err_d=%u reg_loop=%u oam_up=%u); SDK reset %u/%u\n",
		 gate_d, s->tx_sid, rx_err_d, reg_loop, s->oam_up,
		 p->pbo_wedge.recoveries, EPON_WEDGE_MAX_REC);
	err = rtl9603d_pbo_sdk_reset(p, false);
	if (err)
		dev_err(p->dev, "PBO_US wedge auto-recovery failed: %d\n", err);
}

static void rtl9603d_pbo_wedge_tick(struct rtl9603d_pon *p, int los,
				    bool llid_valid)
{
	struct rtl9603d_pbo_wedge *w = &p->pbo_wedge;
	struct rtl9603d_pbo_wedge_sample s;
	enum rtl9603d_wedge_action act;
	u32 prev_gate, prev_rx_err, reg_loop;

	if (!rtl9603d_pbo_wedge_active(p, los)) {
		rtl9603d_pbo_wedge_disarm(w);
		return;
	}

	s.now_ms = (u32)ktime_to_ms(ktime_get());
	if (w->primed && (u32)(s.now_ms - w->last_sample_ms) < EPON_WEDGE_CHECK_MS)
		return;

	s.gate0 = 0;
	if (regmap_read(p->switch_regmap, RTL9603D_EPON_CNT_RX_GATE, &s.gate0))
		return;
	s.tx_sid = readl(p->pbo + RTL9603D_PBO_US_TX_SID_CNT);
	s.rx_err = readl(p->pbo + RTL9603D_PBO_US_RX_ERR_CNT);
	s.reg_done = p->cnt_reg_done;
	s.llid_valid = llid_valid;
	s.oam_up = p->oam_up;

	prev_gate = w->prev_gate0;
	prev_rx_err = w->prev_rx_err;
	reg_loop = s.oam_up ? 0U :
		   (w->reg_loop_cnt + (u32)(s.reg_done - w->prev_reg_done));
	act = rtl9603d_pbo_wedge_eval(w, &s);
	if (act == WEDGE_ACT_EXHAUSTED)
		dev_err(p->dev, "PBO_US wedge recovery budget exhausted (%u/%u); leaving hardware until manual pbo_init\n",
			w->recoveries, EPON_WEDGE_MAX_REC);
	else if (act == WEDGE_ACT_RECOVER)
		rtl9603d_pbo_wedge_log_and_recover(p, &s,
						   (u32)(s.gate0 - prev_gate),
						   (u32)(s.rx_err - prev_rx_err),
						   reg_loop);
}

static void rtl9603d_epon_handle_pending(struct rtl9603d_pon *p,
					 unsigned long bits)
{
	if (test_bit(EPON_PEND_DEREG, &bits)) {
		(void)rtl9603d_epon_llid_set(p, 0, false,
					     RTL9603D_EPON_LLID_NONE, NULL);
		p->oam_up = false;
		p->cnt_dereg++;
		dev_info(p->dev, "EPON deregistered by OLT, LLID0 dropped\n");
		rtl9603d_epon_event_push(p, 0, RTL9603D_EPON_EV_DEREGISTERED);
	}
	if (test_bit(EPON_PEND_NACK, &bits)) {
		p->cnt_refused++;
		dev_info(p->dev, "EPON registration refused by OLT (Nack)\n");
		rtl9603d_epon_event_push(p, 0, RTL9603D_EPON_EV_REFUSED);
	}
}

static void rtl9603d_epon_update_los(struct rtl9603d_pon *p, u32 rx, int los)
{
	if (los == p->last_los)
		return;
	if (los) {
		rtl9603d_epon_los_drop_all(p);
		p->oam_up = false;
		dev_info(p->dev, "EPON LOS (rx_state=0x%03x)\n", rx & 0x1ffU);
		rtl9603d_epon_event_push(p, 0, RTL9603D_EPON_EV_LOS);
	} else {
		dev_info(p->dev, "EPON signal lock (rx_state=0x%03x)\n", rx & 0x1ffU);
		rtl9603d_epon_event_push(p, 0, RTL9603D_EPON_EV_SIGNAL);
	}
	p->last_los = los;
}

static void rtl9603d_epon_update_llid0(struct rtl9603d_pon *p, bool *valid_out)
{
	u16 llid = RTL9603D_EPON_LLID_NONE;
	bool valid = false;

	rtl9603d_epon_llid_get(p, 0, NULL, &llid, &valid);
	*valid_out = valid;
	if (valid && !(p->llid_flows & BIT(0))) {
		int err = rtl9603d_epon_llid_drain_data(p, 0);

		if (err) {
			dev_warn_ratelimited(p->dev,
					     "deferring LLID0 data flow open due to drain error: %d\n",
					     err);
			*valid_out = false;
			return;
		}
		if (!p->data_hold)
			rtl9603d_epon_llid_flows(p, 0, true);
		else
			p->llid_flows |= BIT(0);
		p->cnt_reg_done++;
		dev_info(p->dev, "EPON LLID0 registered (0x%04x, flows=%s)\n",
			 llid, p->data_hold ? "held" : "open");
		rtl9603d_epon_event_push(p, 0, RTL9603D_EPON_EV_REGISTERED);
	} else if (!valid && (p->llid_flows & BIT(0))) {
		rtl9603d_epon_llid_flows(p, 0, false);
		p->oam_up = false;
		p->cnt_dereg++;
		dev_info(p->dev, "EPON LLID0 cleared by MAC\n");
		rtl9603d_epon_event_push(p, 0, RTL9603D_EPON_EV_DEREGISTERED);
	}
}

static void rtl9603d_epon_work_fn(struct work_struct *work)
{
	struct rtl9603d_pon *p = container_of(to_delayed_work(work),
					      struct rtl9603d_pon, epon_work);
	unsigned long bits;
	bool valid = false;
	u32 rx;
	int los;
	unsigned int next_ms = EPON_WATCH_IDLE_MS;

	mutex_lock(&p->lock);
	if (p->removing || !p->epon_mode) {
		mutex_unlock(&p->lock);
		return;
	}

	bits = xchg(&p->pending, 0);
	rtl9603d_epon_poll_intr(p);
	rtl9603d_epon_handle_pending(p, bits);

	rx = readl(p->serdes + RTL9603D_SDS_EXT_REG29);
	los = ((rx >> 4) & 0xfU) != 1U;
	rtl9603d_epon_update_los(p, rx, los);
	rtl9603d_epon_cdr_tick(p, rx);

	if (!los) {
		rtl9603d_epon_update_llid0(p, &valid);
		if (!valid)
			next_ms = EPON_WATCH_FAST_MS;
	} else {
		next_ms = EPON_WATCH_FAST_MS;
	}
	rtl9603d_pbo_wedge_tick(p, los, valid);

	schedule_delayed_work(&p->epon_work, msecs_to_jiffies(next_ms));
	mutex_unlock(&p->lock);
}

static void rtl9603d_tx_power_fn(struct work_struct *work)
{
	struct rtl9603d_pon *p = container_of(to_delayed_work(work),
					      struct rtl9603d_pon, tx_power_work);
	bool telemetry_err = false;
	const char *fault = rtl9603d_check_ddm_before_enable(p, &telemetry_err);

	mutex_lock(&p->lock);
	if (!p->removing && p->laser_tx_held && p->laser_auth) {
		p->laser_tx_held = false;
		if (fault || p->tx_tripped) {
			if (fault && telemetry_err)
				p->telemetry_fault = true;
			rtl9603d_tx_safety_cutoff(p, fault ?: p->tx_trip_reason);
		} else {
			p->ddm_fail_cnt = 0;
			p->telemetry_fault = false;
			sds_enable_laser(p);
			dev_info(p->dev, "optical laser re-enabled after OLT timer\n");
		}
	}
	mutex_unlock(&p->lock);
}

/*
 * Exact RTL9603CVD EPON SerDes bring-up extracted verbatim from the unit's
 * stock Linux-4.4.140 dal_rtl9603cvd_ponmac_mode_set(EPON) (0x801eaf08..
 * 0x801eb380) and cross-checked against rtk_reg_t + reglist-rtl9607c.csv.
 * Keeps TX_DISABLE_OPTIC / BURST_OE / FORCE_BEN strictly OFF.
 */
struct rtl9603d_reg_patch {
	u32 off;
	u32 mask;
	u32 val;
};

static const struct rtl9603d_reg_patch rtl9603d_epon_sds_init[] = {
	{ 0x0a4, 0x00010000, 0x00010000 }, /* WSDS_DIG_1D: CFG_SFT_RSTB_INF_TX=1 */
	{ 0x0a4, 0x00008000, 0x00000000 }, /* WSDS_DIG_1D: CFG_SFT_RSTB_INF_RX=0 */
	{ 0x0a4, 0x00008000, 0x00008000 }, /* WSDS_DIG_1D: CFG_SFT_RSTB_INF_RX=1 */
	{ 0x030, 0x00000010, 0x00000000 }, /* WSDS_DIG_00: CFG_FRC_125M_EN=0 */
};

/*
 * Exact RTL9607C rev C (CHIP_REV_ID_C=3) EPON SerDes analog init from
 * dal_rtl9607c_ponmac.c _rtl9607c_ponMacEponModeV3_set() (2021/12/28),
 * verified field-by-field against reglist/regfieldlist-rtl9607c.csv.
 */
static const struct rtl9603d_reg_patch rtl9603d_epon_sds_com[] = {
	{ 0xc00, 0x00000800, 0x00000000 }, /* FIB_REG0: FP_CFG_FIB_PDOWN=0 */
	{ 0x808, 0x00000300, 0x00000100 }, /* SDS_REG2: SP_SDS_FRC_AN=1 (NWAY disable) */
	{ 0x038, 0x00000400, 0x00000000 }, /* WSDS_DIG_02: REG_EN_PDOWN_BEN=0 */
	{ 0x7ac, 0x00000800, 0x00000800 }, /* SDS_ANA_EPON_REG43: REG_CMU_TX_DLY_CLKSEL=1 */
	{ 0x5e8, 0x00000008, 0x00000000 }, /* SDS_ANA_COM_REG26: REG_CMU_EN_WD_TX=0 */
	{ 0x5dc, 0x00008000, 0x00000000 }, /* SDS_ANA_COM_REG23: REG_CMU_EN_WD_RX=0 */
	{ 0x788, 0x00000080, 0x00000000 }, /* SDS_ANA_EPON_REG34: REG_CMU_EN_WD_GPHY=0 */
	{ 0x5e0, 0x00007800, 0x00006800 }, /* SDS_ANA_COM_REG24: REG_CMU_CP_I_TX=0xd */
	{ 0x5e0, 0x0000000e, 0x00000000 }, /* SDS_ANA_COM_REG24: REG_CMU_LPF_CP_TX=0 */
	{ 0x5b8, 0x0000001f, 0x00000007 }, /* SDS_ANA_COM_REG14: REG_Z0_PADJR=0x7 */
	{ 0x5bc, 0x0000f000, 0x00008000 }, /* SDS_ANA_COM_REG15: REG_Z0_NADJR=0x8 */
	{ 0x588, 0x0000e000, 0x0000c000 }, /* SDS_ANA_COM_REG02: REG_CDR_KI=0x6 */
	{ 0x588, 0x00001c00, 0x00000800 }, /* SDS_ANA_COM_REG02: REG_CDR_KP1=0x2 */
	{ 0x588, 0x00000380, 0x00000000 }, /* SDS_ANA_COM_REG02: REG_CDR_KP2=0x0 */
	{ 0x5b4, 0x000000e0, 0x00000040 }, /* SDS_ANA_COM_REG13: REG_TX_AMP=0x2 */
	{ 0x594, 0x00000004, 0x00000004 }, /* SDS_ANA_COM_REG05: REG_RX_EQ_HOLD=1 */
	{ 0x598, 0x0000fe00, 0x00008000 }, /* SDS_ANA_COM_REG06: REG_RX_EQ_IN=0x40 */
	{ 0x5a4, 0x0000007c, 0x0000007c }, /* SDS_ANA_COM_REG09: REG_RX_TIMER_BER=0x1f */
	{ 0x5ac, 0x00000010, 0x00000000 }, /* SDS_ANA_COM_REG11: REG_RX_EQ_ADP_SEL=0 */
	{ 0x794, 0x00000020, 0x00000020 }, /* SDS_ANA_EPON_REG37: REG_CMU_GPHY_DLY_CLKSEL=1 */
	{ 0x5f8, 0x0000f000, 0x00003000 }, /* SDS_ANA_COM_REG30: REG_CMU_CP_I_GPHY=0x3 */
	{ 0x5f8, 0x00000400, 0x00000400 }, /* SDS_ANA_COM_REG30: REG_CMU_ICP_SEL_LBW_GPHY=1 */
	{ 0x5f8, 0x0000001c, 0x00000008 }, /* SDS_ANA_COM_REG30: REG_CMU_LPF_CP_GPHY=0x2 */
	{ 0x5fc, 0x0000e000, 0x00000000 }, /* SDS_ANA_COM_REG31: REG_CMU_LPF_RS_GPHY=0 */
	{ 0x798, 0x00000800, 0x00000000 }, /* SDS_ANA_EPON_REG38: REG_CMU_REF_SEL_TX=0 */
};

static const struct rtl9603d_reg_patch rtl9603d_epon_sds_post[] = {
	{ 0x030, 0x00000100, 0x00000000 }, /* WSDS_DIG_00: CFG_SFT_RSTB=0 */
	{ 0x030, 0x00000100, 0x00000100 }, /* WSDS_DIG_00: CFG_SFT_RSTB=1 */
	{ 0x804, 0x00000f00, 0x00000000 }, /* SDS_REG1 */
	{ 0x808, 0x00003000, 0x00001000 }, /* SDS_REG2: SP_FRC_IPG=1 */
	{ 0xa30, 0x00000007, 0x00000003 }, /* SDS_EXT_REG12: SEP_CFG_IPG_CNT=3 */
	{ 0xa18, 0x0000ffff, 0x00000043 }, /* SDS_EXT_REG6: SEP_CFG_FEC_MK_OPT */
	{ 0xa34, 0xffffffff, 0x00004e6a }, /* SDS_EXT_REG13 (RTL9607C rev C V3) */
	{ 0xa3c, 0xffffffff, 0x00001562 }, /* SDS_EXT_REG15 (RTL9607C rev C V3) */
	{ 0xa40, 0xffffffff, 0x0000bd2a }, /* SDS_EXT_REG16 (RTL9607C rev C V3) */
	{ 0x81c, 0xffffffff, 0x00000059 }, /* SDS_REG7 (RTL9607C rev C V3) */
	{ 0x034, 0xffffffff, 0x0000000c }, /* WSDS_DIG_01 = EPON */
};

static const struct rtl9603d_reg_patch rtl9603d_epon_mac_init[] = {
	{ 0x036000, 0x003f0000, 0x000c0000 }, /* EPON_FEC_CONFIG */
	{ 0x036014, 0x00008000, 0x00008000 }, /* EPON_DEBUG1 */
	{ 0x036028, 0x00000fff, 0x000008a0 }, /* LASER_ON_OFF_TIME (matches odi) */
	{ 0x036008, 0x01ffffff, 0x00e50004 }, /* EPON_ASIC_TIMING_ADJUST2 */
	{ 0x036004, 0x00ff0000, 0x00040000 }, /* EPON_ASIC_TIMING_ADJUST1 */
	{ 0x036000, 0x00008000, 0x00008000 }, /* EPON_FEC_CONFIG bypass DS FEC */
	{ 0x036038, 0x00000024, 0x00000024 }, /* EP_MISC */
	{ 0x036010, 0x000001fe, 0x00000008 }, /* EPON_RGSTR2 pending grants = 4 */
	{ 0x036014, 0x00003800, 0x00002000 }, /* EPON_DEBUG1 */
	{ 0x0360f8, 0x000000ff, 0x00000001 }, /* EPON_REG_ACK */
	{ 0x03609c, 0x00000005, 0x00000000 }, /* EPON_MPCP_CTR */
	{ 0x0360a4, 0x00000003, 0x00000001 }, /* EPON_DECRYP_CFG */
	{ 0x036034, 0x003f0000, 0x00030000 }, /* EPON_TIME_CTRL */
	{ 0x036120, 0xffffffff, 0x00000000 }, /* EPON_SCH_TIMING */
	{ 0x0360f0, 0x00000002, 0x00000000 }, /* EPON_MISC_CFG */
	{ 0x03613c, 0x00000002, 0x00000002 }, /* CLR_INVLD_LID_GN pulse */
	{ 0x03614c, 0xffffffff, 0x00000000 }, /* EPON_REG_BAK0 */
	{ 0x03613c, 0x00000002, 0x00000000 },
	{ 0x036188, 0x00010000, 0x00000000 }, /* EPON_ASIC_OPTI1 */
	{ 0x036014, 0x00010000, 0x00010000 }, /* EPON_DEBUG1 */
};

static int rtl9603d_pbo_mode_apply(struct rtl9603d_pon *p)
{
	u32 us, ds;
	int err;

	if (!p->pbo_ready || !p->pbo)
		return 0;
	us = readl(p->pbo + RTL9603D_PBO_US_CTRL);
	ds = readl(p->pbo + RTL9603D_PBO_DS_CTRL);
	if (p->epon_mode) {
		us |= RTL9603D_PBO_CTL_EPON_MODE | RTL9603D_PBO_CTL_PBUF_EN;
		ds |= RTL9603D_PBO_CTL_EPON_MODE | RTL9603D_PBO_CTL_PBUF_EN;
	} else {
		(void)rtl9603d_pbo_epon_sched_apply(p, false);
		us &= ~RTL9603D_PBO_CTL_EPON_MODE;
		ds &= ~RTL9603D_PBO_CTL_EPON_MODE;
	}
	writel(us, p->pbo + RTL9603D_PBO_US_CTRL);
	writel(ds, p->pbo + RTL9603D_PBO_DS_CTRL);
	if (p->epon_mode) {
		err = rtl9603d_pbo_epon_sched_apply(p, true);
		if (err)
			return err;
		/* Keep OAM flow 8 open; data flows 0..7 wait for LLID0. */
		rtl9603d_pbo_sidvalid_set(p, rtl9603d_epon_oam_flow(0), true);
	}
	return 0;
}

static int rtl9603d_epon_hw_init(struct rtl9603d_pon *p)
{
	unsigned int i;
	u32 pon_ctrl = 0;
	int err;

	for (i = 0; i < ARRAY_SIZE(rtl9603d_epon_sds_init); i++)
		rtl9603d_sds_rmw(p, rtl9603d_epon_sds_init[i].off,
				 rtl9603d_epon_sds_init[i].mask,
				 rtl9603d_epon_sds_init[i].val);

	rtl9603d_sw_rmw(p, RTL9603D_SERDES_PON_CTRL,
			RTL9603D_SERDES_PON_CTRL_MODE,
			RTL9603D_SERDES_PON_CTRL_MODE_OFF);
	usleep_range(100, 200);

	for (i = 0; i < ARRAY_SIZE(rtl9603d_epon_sds_com); i++)
		rtl9603d_sds_rmw(p, rtl9603d_epon_sds_com[i].off,
				 rtl9603d_epon_sds_com[i].mask,
				 rtl9603d_epon_sds_com[i].val);

	err = regmap_update_bits(p->switch_regmap, RTL9603D_SERDES_PON_CTRL,
				 RTL9603D_SERDES_PON_CTRL_MODE,
				 RTL9603D_SERDES_PON_CTRL_MODE_EPON);
	if (!err)
		err = regmap_read(p->switch_regmap, RTL9603D_SERDES_PON_CTRL,
				  &pon_ctrl);
	if (err || (pon_ctrl & RTL9603D_SERDES_PON_CTRL_MODE) !=
		   RTL9603D_SERDES_PON_CTRL_MODE_EPON) {
		rtl9603d_tx_safety_cutoff(p, "init_error");
		return err ?: -EIO;
	}
	/* RTL9607C: do NOT touch 0x0000e0 (SFP_REG_CTRL3 bits 23:8 are RESERVED). */
	usleep_range(100, 200);

	for (i = 0; i < ARRAY_SIZE(rtl9603d_epon_sds_post); i++)
		rtl9603d_sds_rmw(p, rtl9603d_epon_sds_post[i].off,
				 rtl9603d_epon_sds_post[i].mask,
				 rtl9603d_epon_sds_post[i].val);

	rtl9603d_sds_rmw(p, RTL9603D_WSDS_DIG_00, RTL9603D_WSDS_DIG_00_RX_RSTB, 0);
	usleep_range(100, 200);
	for (i = 0; i < ARRAY_SIZE(rtl9603d_epon_mac_init); i++)
		rtl9603d_sw_rmw(p, rtl9603d_epon_mac_init[i].off,
				rtl9603d_epon_mac_init[i].mask,
				rtl9603d_epon_mac_init[i].val);
	rtl9603d_sds_rmw(p, RTL9603D_WSDS_DIG_00,
			 RTL9603D_WSDS_DIG_00_RX_RSTB,
			 RTL9603D_WSDS_DIG_00_RX_RSTB);

	/* Ensure Slow Protocols OAM trap & priority on switch core */
	regmap_update_bits(p->switch_regmap, RTL9603D_OAM_EN,
			   RTL9603D_OAM_EN_PORT(RTL9603D_PORT_PON),
			   RTL9603D_OAM_EN_PORT(RTL9603D_PORT_PON));
	regmap_update_bits(p->switch_regmap, RTL9603D_OAM_CTRL_0,
			   RTL9603D_OAM_CTRL_0_PRIO_MASK, 7U);

	/* DS PBO accumulation flow-control low bound (RTL9607C V3 SDK). */
	rtl9603d_sw_rmw(p, RTL9607C_PON_INBW_LBOUND, GENMASK(23, 0), 0xfda000U);

	/*
	 * Note: skip global SOFTWARE_RST.SW_RST (0x108 BIT(10)) during runtime
	 * opt-in init so live DSA LAN/VLAN state is preserved; SerDes digital +
	 * EPON MAC reset above handles link bring-up.
	 * Strictly keep laser OFF after SerDes/MAC init.
	 */
	sds_keep_laser_off(p);
	p->laser_auth = false;
	p->laser_tx_held = false;
	p->last_los = -1;
	p->cdr_waiting = false;
	err = rtl9603d_pbo_mode_apply(p);
	if (err) {
		p->pbo_ready = false;
		return err;
	}
	dev_info(p->dev, "RTL960x EPON SerDes+MAC init applied (laser OFF)\n");
	return 0;
}

static int rtl9603d_apply_mode(struct rtl9603d_pon *p, bool epon, bool start_work)
{
	u32 v;
	int err;

	cancel_delayed_work(&p->epon_work);
	cancel_delayed_work(&p->tx_power_work);
	sds_keep_laser_off(p);
	p->laser_auth = false;
	p->laser_tx_held = false;
	p->oam_up = false;
	p->llid_flows = 0;
	rtl9603d_pbo_wedge_reset(&p->pbo_wedge);

	regmap_update_bits(p->switch_regmap, RTL9603D_SERDES_PON_CTRL,
			   RTL9603D_SERDES_PON_CTRL_MODE,
			   epon ? RTL9603D_SERDES_PON_CTRL_MODE_EPON :
				  RTL9603D_SERDES_PON_CTRL_MODE_GPON);
	udelay(100);
	sds_keep_laser_off(p);

	p->epon_mode = epon;
	if (epon) {
		p->gpon_awake = false;
		err = rtl9603d_epon_hw_init(p);
		if (err)
			return err;
		if (start_work)
			schedule_delayed_work(&p->epon_work,
					      msecs_to_jiffies(EPON_WATCH_FAST_MS));
		return 0;
	}

	err = rtl9603d_pbo_mode_apply(p);
	if (err) {
		p->pbo_ready = false;
		return err;
	}
	writel(readl(p->gpon + RTL9603D_GPON_RESET_CTRL) |
	       RTL9603D_GPON_RESET_CTRL_TRIGGER,
	       p->gpon + RTL9603D_GPON_RESET_CTRL);
	writel(readl(p->gpon + RTL9603D_GPON_RESET_CTRL) &
	       ~RTL9603D_GPON_RESET_CTRL_TRIGGER,
	       p->gpon + RTL9603D_GPON_RESET_CTRL);

	err = readl_poll_timeout(p->gpon + RTL9603D_GPON_RESET_CTRL, v,
				 v & RTL9603D_GPON_RESET_CTRL_DONE,
				 100, 20000);
	if (err) {
		dev_warn(p->dev, "GPON reset did not complete (ctrl=0x%08x)\n", v);
		rtl9603d_tx_safety_cutoff(p, "init_error");
	}

	p->gpon_rev = readl(p->gpon + RTL9603D_GPON_REVISION);
	p->gpon_selftest = readl(p->gpon + RTL9603D_GPON_MEM_SELFTEST);
	p->post_onu_ctrl = readl(p->gpon + RTL9603D_ONU_CTRL);
	p->post_ds_los = readl(p->gpon + RTL9603D_GTC_DS_LOS);
	p->gpon_awake = (p->post_onu_ctrl != RTL9603D_GPON_NO_RESPONSE);
	return 0;
}

/* ---- /dev/pon0epon misc character device ---- */

static int rtl9603d_epon_dev_open(struct inode *inode, struct file *file)
{
	struct rtl9603d_pon *p = container_of(file->private_data,
					      struct rtl9603d_pon, miscdev);

	(void)inode;
	if (atomic_cmpxchg(&p->dev_open, 0, 1) != 0)
		return -EBUSY;
	file->private_data = p;
	return 0;
}

static int rtl9603d_epon_dev_release(struct inode *inode, struct file *file)
{
	struct rtl9603d_pon *p = file->private_data;

	(void)inode;
	atomic_set(&p->dev_open, 0);
	return 0;
}

static __poll_t rtl9603d_epon_dev_poll(struct file *file, poll_table *wait)
{
	struct rtl9603d_pon *p = file->private_data;
	unsigned long flags;
	__poll_t mask = EPOLLOUT | EPOLLWRNORM;

	poll_wait(file, &p->rx_wq, wait);
	spin_lock_irqsave(&p->rx_lock, flags);
	if (p->rx_head != p->rx_tail)
		mask |= EPOLLIN | EPOLLRDNORM;
	spin_unlock_irqrestore(&p->rx_lock, flags);
	return mask;
}

static ssize_t rtl9603d_epon_dev_read(struct file *file, char __user *ubuf,
				      size_t count, loff_t *ppos)
{
	struct rtl9603d_pon *p = file->private_data;
	struct rtl9603d_epon_rx_slot *slot;
	unsigned long flags;
	u8 hdr[RTL9603D_EPON_HDR_LEN];
	size_t total;
	ssize_t out;
	int ret;

	(void)ppos;
	if (count < RTL9603D_EPON_HDR_LEN)
		return -EINVAL;

	slot = kmalloc(sizeof(*slot), GFP_KERNEL);
	if (!slot)
		return -ENOMEM;

	for (;;) {
		spin_lock_irqsave(&p->rx_lock, flags);
		if (p->rx_head != p->rx_tail) {
			total = RTL9603D_EPON_HDR_LEN + p->rx_ring[p->rx_tail].len;
			if (count < total) {
				spin_unlock_irqrestore(&p->rx_lock, flags);
				out = -EMSGSIZE;
				goto free_slot;
			}
			*slot = p->rx_ring[p->rx_tail];
			p->rx_tail = (p->rx_tail + 1U) % EPON_RX_RING_SLOTS;
			spin_unlock_irqrestore(&p->rx_lock, flags);
			break;
		}
		spin_unlock_irqrestore(&p->rx_lock, flags);

		if (file->f_flags & O_NONBLOCK) {
			out = -EAGAIN;
			goto free_slot;
		}
		ret = wait_event_interruptible(p->rx_wq,
					       READ_ONCE(p->rx_head) != READ_ONCE(p->rx_tail));
		if (ret) {
			out = ret;
			goto free_slot;
		}
	}

	hdr[0] = slot->kind;
	hdr[1] = slot->idx;
	hdr[2] = slot->event;
	hdr[3] = 0;
	if (copy_to_user(ubuf, hdr, RTL9603D_EPON_HDR_LEN)) {
		out = -EFAULT;
		goto free_slot;
	}
	if (slot->len && copy_to_user(ubuf + RTL9603D_EPON_HDR_LEN,
				      slot->data, slot->len)) {
		out = -EFAULT;
		goto free_slot;
	}
	out = (ssize_t)total;

free_slot:
	kfree(slot);
	return out;
}

static ssize_t rtl9603d_epon_dev_write(struct file *file,
				       const char __user *ubuf,
				       size_t count, loff_t *ppos)
{
	struct rtl9603d_pon *p = file->private_data;
	int rc;

	(void)ppos;
	if (count < RTL9603D_EPON_HDR_LEN + RTL9603D_EPON_FRAME_MIN ||
	    count > sizeof(p->tx_buf))
		return -EINVAL;

	mutex_lock(&p->lock);
	if (copy_from_user(p->tx_buf, ubuf, count)) {
		mutex_unlock(&p->lock);
		return -EFAULT;
	}
	if (p->tx_buf[0] != RTL9603D_EPON_MSG_OAM_TX ||
	    p->tx_buf[2] != 0 || p->tx_buf[3] != 0) {
		mutex_unlock(&p->lock);
		return -EINVAL;
	}
	rc = rtl9603d_epon_tx_oam(p, p->tx_buf[1],
				  p->tx_buf + RTL9603D_EPON_HDR_LEN,
				  (u32)(count - RTL9603D_EPON_HDR_LEN));
	mutex_unlock(&p->lock);
	return rc ? rc : (ssize_t)count;
}

static long rtl9603d_epon_ioc_mib(struct rtl9603d_pon *p, void __user *uarg)
{
	struct rtl9603d_epon_mib_arg a;
	u32 reg, lo = 0, hi = 0, hi2 = 0;

	if (copy_from_user(&a, uarg, sizeof(a)))
		return -EFAULT;
	if (a.port > RTL9603D_PORT_CPU || (a.offset & 3U))
		return -EINVAL;
	{
		u32 span = a.is_64bit ? 4U : 0U;

		if ((a.offset >= 0x600U && a.offset + span <= 0x67cU) ||
		    (a.offset + span <= RTL9603D_MIB_MAX_OFFSET))
			reg = RTL9603D_MIB_PORT_BASE +
			      a.port * RTL9603D_MIB_PORT_STRIDE + a.offset;
		else
			return -EINVAL;
	}

	if (a.is_64bit) {
		regmap_read(p->switch_regmap, reg + 4, &hi);
		regmap_read(p->switch_regmap, reg, &lo);
		regmap_read(p->switch_regmap, reg + 4, &hi2);
		if (hi != hi2)
			regmap_read(p->switch_regmap, reg, &lo);
		a.value = ((u64)hi2 << 32) | lo;
	} else {
		regmap_read(p->switch_regmap, reg, &lo);
		a.value = lo;
	}
	return copy_to_user(uarg, &a, sizeof(a)) ? -EFAULT : 0;
}

static void rtl9603d_laser_force_off(struct rtl9603d_pon *p)
{
	cancel_delayed_work(&p->tx_power_work);
	cancel_delayed_work(&p->tx_safety_work);
	p->laser_auth = false;
	p->laser_tx_held = false;
	rtl9603d_tx_safety_clear(p);
	sds_keep_laser_off(p);
	dev_info(p->dev, "optical laser OFF\n");
}

static int rtl9603d_laser_try_enable(struct rtl9603d_pon *p, const char *fault,
				     bool telemetry_err, bool require_epon,
				     const char *src)
{
	if ((require_epon && !p->epon_mode) || p->tx_tripped)
		return -EPERM;
	if (fault) {
		if (telemetry_err)
			p->telemetry_fault = true;
		rtl9603d_tx_safety_cutoff(p, fault);
		return -EIO;
	}
	p->ddm_fail_cnt = 0;
	p->telemetry_fault = false;
	p->laser_auth = true;
	p->laser_tx_held = false;
	sds_enable_laser(p);
	dev_warn(p->dev, "optical laser ENABLED (%s)\n", src);
	return 0;
}

static long rtl9603d_epon_ioc_laser_set(struct rtl9603d_pon *p,
					 void __user *uarg)
{
	struct rtl9603d_epon_laser_arg a;
	const char *fault = NULL;
	bool telemetry_err = false;
	long ret = 0;

	if (copy_from_user(&a, uarg, sizeof(a)))
		return -EFAULT;
	if (a.enable) {
		if (a.confirm_magic != RTL9603D_EPON_LASER_MAGIC)
			return -EPERM;
		fault = rtl9603d_check_ddm_before_enable(p, &telemetry_err);
	}

	mutex_lock(&p->lock);
	if (!a.enable)
		rtl9603d_laser_force_off(p);
	else
		ret = rtl9603d_laser_try_enable(p, fault, telemetry_err, true,
						"explicit UCI opt-in");
	mutex_unlock(&p->lock);
	return ret;
}

static int rtl9603d_tx_power_resume(struct rtl9603d_pon *p, const char *fault,
				    bool telemetry_err)
{
	p->laser_tx_held = false;
	if (!p->laser_auth || p->tx_tripped)
		return 0;
	if (fault) {
		if (telemetry_err)
			p->telemetry_fault = true;
		rtl9603d_tx_safety_cutoff(p, fault);
		return -EIO;
	}
	p->ddm_fail_cnt = 0;
	p->telemetry_fault = false;
	sds_enable_laser(p);
	return 0;
}

static long rtl9603d_epon_ioc_tx_power(struct rtl9603d_pon *p,
				       void __user *uarg)
{
	struct rtl9603d_epon_tx_power_arg a;
	const char *fault = NULL;
	bool telemetry_err = false;
	long ret = 0;

	if (copy_from_user(&a, uarg, sizeof(a)))
		return -EFAULT;
	if (a.seconds > 0xffffU)
		return -EINVAL;
	if (a.seconds == 0)
		fault = rtl9603d_check_ddm_before_enable(p, &telemetry_err);

	mutex_lock(&p->lock);
	cancel_delayed_work(&p->tx_power_work);
	if (a.seconds == 0) {
		ret = rtl9603d_tx_power_resume(p, fault, telemetry_err);
	} else {
		p->laser_tx_held = true;
		sds_keep_laser_off(p);
		if (a.seconds != 0xffffU)
			schedule_delayed_work(&p->tx_power_work,
					      (unsigned long)a.seconds * HZ);
	}
	mutex_unlock(&p->lock);
	return ret;
}

static int rtl9603d_epon_reg_drain(struct rtl9603d_pon *p, unsigned int idx)
{
	int err;

	if (rtl9603d_epon_any_llid_valid(p))
		return 0;
	err = rtl9603d_epon_llid_drain_data(p, idx);
	if (err)
		return err;
	err = rtl9603d_pbo_queue_drain(p, rtl9603d_epon_oam_flow(idx));
	if (err)
		dev_warn_ratelimited(p->dev,
				     "PBO US OAM queue %u drain timeout: %d\n",
				     rtl9603d_epon_oam_flow(idx), err);
	return err;
}

static long rtl9603d_epon_ioc_register(struct rtl9603d_pon *p,
				       void __user *uarg)
{
	struct rtl9603d_epon_register_arg a;
	int err;

	if (copy_from_user(&a, uarg, sizeof(a)))
		return -EFAULT;
	if (a.idx >= RTL9603D_EPON_LLIDS)
		return -EINVAL;
	if (!is_valid_ether_addr(a.mac))
		return -EADDRNOTAVAIL;
	if (!p->epon_mode)
		return -ENETDOWN;
	if (!p->laser_on)
		return -EPERM;
	err = rtl9603d_epon_llid_set(p, a.idx, false,
				     RTL9603D_EPON_LLID_NONE, a.mac);
	if (err)
		return err;
	err = rtl9603d_epon_reg_drain(p, a.idx);
	if (err)
		return err;
	rtl9603d_epon_hw_register(p, a.idx);
	return 0;
}

static int rtl9603d_epon_oam_data_set(struct rtl9603d_pon *p, unsigned int idx,
				      bool hold)
{
	bool valid = false;

	p->data_hold = hold;
	rtl9603d_epon_llid_get(p, idx, NULL, NULL, &valid);
	if (valid)
		rtl9603d_epon_llid_flows(p, idx, !hold);
	return 0;
}

static long rtl9603d_epon_oam_ctrl_apply(struct rtl9603d_pon *p,
					 const struct rtl9603d_epon_oam_arg *a)
{
	switch (a->what) {
	case RTL9603D_EPON_OAM_UP:
		return rtl9603d_epon_oam_hw_up(p);
	case RTL9603D_EPON_OAM_DOWN:
		p->oam_up = false;
		return 0;
	case RTL9603D_EPON_OAM_LOOPBACK_ON:
		return rtl9603d_epon_oam_hw_loopback(p, true);
	case RTL9603D_EPON_OAM_LOOPBACK_OFF:
		return rtl9603d_epon_oam_hw_loopback(p, false);
	case RTL9603D_EPON_OAM_DATA_HOLD:
		return rtl9603d_epon_oam_data_set(p, a->idx, true);
	case RTL9603D_EPON_OAM_DATA_OPEN:
		return rtl9603d_epon_oam_data_set(p, a->idx, false);
	default:
		return -EINVAL;
	}
}

static long rtl9603d_epon_ioc_oam_ctrl(struct rtl9603d_pon *p,
				       void __user *uarg)
{
	struct rtl9603d_epon_oam_arg a;

	if (copy_from_user(&a, uarg, sizeof(a)))
		return -EFAULT;
	if (a.idx >= RTL9603D_EPON_LLIDS)
		return -EINVAL;
	if (!p->epon_mode)
		return -ENETDOWN;
	return rtl9603d_epon_oam_ctrl_apply(p, &a);
}

static long rtl9603d_epon_dev_ioctl(struct file *file, unsigned int cmd,
				    unsigned long arg)
{
	struct rtl9603d_pon *p = file->private_data;
	void __user *uarg = (void __user *)arg;
	long ret = 0;

	if (cmd == RTL9603D_EPON_IOC_PORT_MIB)
		return rtl9603d_epon_ioc_mib(p, uarg);
	if (cmd == RTL9603D_EPON_IOC_LASER_SET)
		return rtl9603d_epon_ioc_laser_set(p, uarg);
	if (cmd == RTL9603D_EPON_IOC_TX_POWER)
		return rtl9603d_epon_ioc_tx_power(p, uarg);

	mutex_lock(&p->lock);
	switch (cmd) {
	case RTL9603D_EPON_IOC_STATUS: {
		struct rtl9603d_epon_status s = { 0 };
		u32 cid = 0, cinfo = 0, pabl = 0;
		u32 rx = readl(p->serdes + RTL9603D_SDS_EXT_REG29);

		regmap_read(p->switch_regmap, RTL9603D_CHIP_ID_WORD, &cid);
		regmap_read(p->switch_regmap, RTL9603D_CHIP_INFO, &cinfo);
		regmap_read(p->switch_regmap,
			    RTL9603D_PORT_ABILITY(RTL9603D_PORT_UNI), &pabl);
		s.active = p->epon_mode ? 1U : 0U;
		s.los = (((rx >> 4) & 0xfU) != 1U) ? 1U : 0U;
		s.laser = p->laser_on ? 1U : 0U;
		s.laser_auth = p->laser_auth ? 1U : 0U;
		s.chip_id = cid;
		s.chip_rev = (cinfo >> RTL9603D_CHIP_INFO_REV_SHIFT) &
			     RTL9603D_CHIP_INFO_REV_MASK;
		s.uni_link = !!(pabl & RTL9603D_PORT_ABILITY_LINK);
		s.rx_state = rx & 0x3ffU;
		if (copy_to_user(uarg, &s, sizeof(s)))
			ret = -EFAULT;
		break;
	}
	case RTL9603D_EPON_IOC_LLID_GET: {
		struct rtl9603d_epon_llid_arg a;
		u16 llid = 0;
		bool valid = false;

		if (copy_from_user(&a, uarg, sizeof(a))) {
			ret = -EFAULT;
			break;
		}
		if (a.idx >= RTL9603D_EPON_LLIDS) {
			ret = -EINVAL;
			break;
		}
		rtl9603d_epon_llid_get(p, a.idx, a.mac, &llid, &valid);
		a.valid = valid ? 1U : 0U;
		a.llid = llid;
		a.pad[0] = 0;
		a.pad[1] = 0;
		if (copy_to_user(uarg, &a, sizeof(a)))
			ret = -EFAULT;
		break;
	}
	case RTL9603D_EPON_IOC_LLID_SET: {
		struct rtl9603d_epon_llid_arg a;

		if (copy_from_user(&a, uarg, sizeof(a))) {
			ret = -EFAULT;
			break;
		}
		if (!p->epon_mode) {
			ret = -ENETDOWN;
			break;
		}
		ret = rtl9603d_epon_llid_set(p, a.idx, !!a.valid,
					     (u16)a.llid, a.mac);
		break;
	}
	case RTL9603D_EPON_IOC_REGISTER:
		ret = rtl9603d_epon_ioc_register(p, uarg);
		break;
	case RTL9603D_EPON_IOC_FEC_GET: {
		struct rtl9603d_epon_fec_arg a = { 0 };

		if (!p->epon_mode) {
			ret = -ENETDOWN;
			break;
		}
		rtl9603d_epon_fec_get(p, &a.us, &a.ds);
		if (copy_to_user(uarg, &a, sizeof(a)))
			ret = -EFAULT;
		break;
	}
	case RTL9603D_EPON_IOC_FEC_SET: {
		struct rtl9603d_epon_fec_arg a;

		if (copy_from_user(&a, uarg, sizeof(a))) {
			ret = -EFAULT;
			break;
		}
		if (a.us > 1U || a.ds > 1U) {
			ret = -EINVAL;
			break;
		}
		if (!p->epon_mode) {
			ret = -ENETDOWN;
			break;
		}
		rtl9603d_epon_fec_set(p, a.us, a.ds);
		break;
	}
	case RTL9603D_EPON_IOC_CHURN_KEY: {
		struct rtl9603d_epon_churn_arg a;
		u32 val, reg;

		if (copy_from_user(&a, uarg, sizeof(a))) {
			ret = -EFAULT;
			break;
		}
		if (a.idx >= RTL9603D_EPON_LLIDS || a.key_idx > 1U) {
			ret = -EINVAL;
			break;
		}
		val = ((u32)a.key[0] << 16) | ((u32)a.key[1] << 8) | a.key[2];
		reg = a.key_idx ? RTL9603D_EPON_CHURN_KEY1(a.idx) :
				  RTL9603D_EPON_CHURN_KEY0(a.idx);
		regmap_update_bits(p->switch_regmap, reg,
				   RTL9603D_EPON_CHURN_KEY_MASK, val);
		break;
	}
	case RTL9603D_EPON_IOC_OAM_CTRL:
		ret = rtl9603d_epon_ioc_oam_ctrl(p, uarg);
		break;
	default:
		ret = -ENOTTY;
		break;
	}
	mutex_unlock(&p->lock);
	return ret;
}

static const struct file_operations rtl9603d_epon_dev_fops = {
	.owner		= THIS_MODULE,
	.open		= rtl9603d_epon_dev_open,
	.release	= rtl9603d_epon_dev_release,
	.read		= rtl9603d_epon_dev_read,
	.write		= rtl9603d_epon_dev_write,
	.poll		= rtl9603d_epon_dev_poll,
	.unlocked_ioctl	= rtl9603d_epon_dev_ioctl,
	.llseek		= noop_llseek,
};

/* ---- PON class callbacks ---- */

static bool rtl9603d_owns_netdev(struct pon_device *pon,
				 const struct net_device *dev)
{
	(void)pon;
	(void)dev;
	return false;
}

static int rtl9603d_gem_add(struct pon_device *pon,
			    const struct pon_gem_config *cfg,
			    unsigned int *flow,
			    struct netlink_ext_ack *extack)
{
	(void)pon; (void)cfg; (void)flow; (void)extack;
	return -EOPNOTSUPP;
}

static void rtl9603d_gem_del(struct pon_device *pon, unsigned int flow)
{
	(void)pon; (void)flow;
}

static int rtl9603d_gem_xmit(struct pon_device *pon, struct sk_buff *skb)
{
	(void)pon;
	kfree_skb(skb);
	return NET_XMIT_DROP;
}

static int rtl9603d_dev_status(struct pon_device *pon,
			       struct pon_dev_status *st)
{
	struct rtl9603d_pon *p = pon_device_get_drvdata(pon);
	u32 rx_state;

	if (p->epon_mode) {
		bool valid = false;
		u16 llid = 0;

		rx_state = readl(p->serdes + RTL9603D_SDS_EXT_REG29);
		rtl9603d_epon_llid_get(p, 0, NULL, &llid, &valid);
		st->type = PON_TYPE_EPON;
		st->onu_state = valid ? PON_ONU_STATE_O5 : PON_ONU_STATE_O1;
		st->onu_id = valid ? (int)llid : -1;
		st->have_alarms = true;
		st->alarms = (rx_state & RTL9603D_SDS_EXT_REG29_SIGNAL) ?
			     0 : PON_ALARM_LOS;
		return 0;
	}

	if (!p->gpon_awake)
		return -ENODEV;

	{
		u32 onu_ctrl = readl(p->gpon + RTL9603D_ONU_CTRL);
		u32 ds_los = readl(p->gpon + RTL9603D_GTC_DS_LOS);

		st->type = PON_TYPE_GPON;
		st->onu_state = onu_ctrl & 0xf;
		if (st->onu_state < PON_ONU_STATE_O1 ||
		    st->onu_state > PON_ONU_STATE_O7)
			st->onu_state = PON_ONU_STATE_O1;
		st->onu_id = ((onu_ctrl >> 8) & 0xff) == 0xff ?
			     -1 : (int)((onu_ctrl >> 8) & 0xff);
		st->have_alarms = true;
		st->alarms = (ds_los & BIT(8)) ? PON_ALARM_LOS : 0;
	}
	return 0;
}

static const struct pon_device_ops rtl9603d_pon_ops = {
	.owns_netdev	= rtl9603d_owns_netdev,
	.gem_add	= rtl9603d_gem_add,
	.gem_del	= rtl9603d_gem_del,
	.gem_xmit	= rtl9603d_gem_xmit,
	.dev_status	= rtl9603d_dev_status,
};

/* ---- Debugfs ---- */

static int rtl9603d_pon_epon_show(struct seq_file *s, void *unused)
{
	struct rtl9603d_pon *p = s->private;
	unsigned int off;
	u32 v;

	(void)unused;
	for (off = 0; off <= 0x1b4; off += 4) {
		if (!regmap_read(p->switch_regmap,
				 RTL9603D_EPON_CTRL + off, &v))
			seq_printf(s, "0x%06x: 0x%08x\n",
				   RTL9603D_EPON_CTRL + off, v);
	}
	return 0;
}
DEFINE_SHOW_ATTRIBUTE(rtl9603d_pon_epon);

static void rtl9603d_seq_gpio_regs(struct seq_file *s, struct rtl9603d_pon *p)
{
	u32 cnr = 0, r04 = 0, dir = 0, dat = 0;
	u32 r38 = 0, gpio_en0 = 0, io_mode = 0;
	int gval = p->tx_disable_gpio ? gpiod_get_value(p->tx_disable_gpio) : -1;

	if (p->gpio0) {
		cnr = readl(p->gpio0 + RTL9603D_GPIO_CNR);
		r04 = readl(p->gpio0 + RTL9603D_GPIO_RSV);
		dir = readl(p->gpio0 + RTL9603D_GPIO_DIR);
		dat = readl(p->gpio0 + RTL9603D_GPIO_DAT);
	}
	regmap_read(p->switch_regmap, RTL9603D_IO_REG_0x38, &r38);
	regmap_read(p->switch_regmap, RTL9603D_IO_GPIO_EN, &gpio_en0);
	regmap_read(p->switch_regmap, RTL9603D_IO_MODE_EN, &io_mode);
	seq_printf(s,
		   "gpio_regs cnr=0x%08x r04=0x%08x dir=0x%08x dat=0x%08x io_gpio_en0=0x%08x r38=0x%08x io_mode_en=0x%08x tx_dis_gpio=%d\n",
		   cnr, r04, dir, dat, gpio_en0, r38, io_mode, gval);
}

static void rtl9603d_seq_ben_cfg(struct seq_file *s, struct rtl9603d_pon *p)
{
	u32 ana17 = readl(p->serdes + RTL9603D_SDS_ANA_COM_REG17);
	u32 dig03 = readl(p->serdes + RTL9603D_WSDS_DIG_03);
	int gval = p->tx_disable_gpio ? gpiod_get_value(p->tx_disable_gpio) : -1;
	int pwr_dir = -1, pwr_dat = -1;

	if (p->gpio0) {
		const u32 pbit = BIT(RTL9603D_TX_PWR_GPIO_PIN);

		pwr_dir = !!(readl(p->gpio0 + RTL9603D_GPIO_DIR) & pbit);
		pwr_dat = !!(readl(p->gpio0 + RTL9603D_GPIO_DAT) & pbit);
	}
	seq_printf(s,
		   "ben_cfg: reg17=0x%08x cml=%u ttl=%u swing=%u dig03=0x%08x txdis_dly=%u tx_dis_gpio=%d gpio0_4_dir=%d gpio0_4_dat=%d\n",
		   ana17,
		   !!(ana17 & RTL9603D_SDS_REG17_BEN_SEL_CML),
		   !!(ana17 & RTL9603D_SDS_REG17_BEN_TTL_OUT),
		   (ana17 & (u32)RTL9603D_SDS_REG17_BEN_SWING_MASK) >>
			RTL9603D_SDS_REG17_BEN_SWING_SHIFT,
		   dig03,
		   (dig03 & (u32)RTL9603D_WSDS_DIG_03_TXDIS_SEL_DLY_MASK) >>
			RTL9603D_WSDS_DIG_03_TXDIS_SEL_DLY_SHIFT,
		   gval, pwr_dir, pwr_dat);
	seq_printf(s,
		   "tx_safety: tripped=%u reason=%s trips=%u max_temp_c=%d max_bias_ma=%u pulse_timeout_ms=%u temp_ok=%u temp_mc=%ld bias_ok=%u bias_ma=%ld telemetry_fault=%u ddm_fails=%u\n",
		   p->tx_tripped, p->tx_trip_reason ?: "none", p->tx_trip_count,
		   tx_max_temp_c, tx_max_bias_ma, tx_pulse_timeout_ms,
		   p->last_temp_valid, p->last_temp_mc,
		   p->last_bias_valid, p->last_bias_ma,
		   p->telemetry_fault, p->ddm_fail_cnt);
}

static int rtl9603d_epon_status_show(struct seq_file *s, void *unused)
{
	struct rtl9603d_pon *p = s->private;
	u32 pon_ctrl = 0, fec = 0, rg1 = 0, rg2 = 0, intr = 0;
	u32 sync_t = 0, laser_t = 0, local_t = 0, drift = 0, err2 = 0;
	u32 disc = 0, fec_c = 0, fec_u = 0, crc8 = 0;
	u32 reg_ack = 0, reg_req = 0, rpt = 0, gate = 0;
	u32 ana00, dig18, fben, rx;
	unsigned int i;

	(void)unused;
	mutex_lock(&p->lock);
	regmap_read(p->switch_regmap, RTL9603D_SERDES_PON_CTRL, &pon_ctrl);
	regmap_read(p->switch_regmap, RTL9603D_EPON_CTRL, &fec);
	regmap_read(p->switch_regmap, RTL9603D_EPON_RGSTR1, &rg1);
	regmap_read(p->switch_regmap, RTL9603D_EPON_RGSTR2, &rg2);
	regmap_read(p->switch_regmap, RTL9603D_EPON_INTR, &intr);
	regmap_read(p->switch_regmap, RTL9603D_EPON_SYNC_TIME, &sync_t);
	regmap_read(p->switch_regmap, RTL9603D_EPON_LASER_TIME, &laser_t);
	regmap_read(p->switch_regmap, RTL9603D_EPON_LOCAL_TIME, &local_t);
	regmap_read(p->switch_regmap, RTL9603D_EPON_DRIFT_DBG, &drift);
	regmap_read(p->switch_regmap, RTL9603D_EPON_ERR2, &err2);

	regmap_read(p->switch_regmap, RTL9603D_EPON_CNT_MPCP_RX_DISC, &disc);
	regmap_read(p->switch_regmap, RTL9603D_EPON_CNT_FEC_CORR, &fec_c);
	regmap_read(p->switch_regmap, RTL9603D_EPON_CNT_FEC_UNCORR, &fec_u);
	regmap_read(p->switch_regmap, RTL9603D_EPON_CNT_CRC8_ERR, &crc8);
	regmap_read(p->switch_regmap, RTL9603D_EPON_CNT_TX_REG_ACK, &reg_ack);
	regmap_read(p->switch_regmap, RTL9603D_EPON_CNT_TX_REPORT, &rpt);
	regmap_read(p->switch_regmap, RTL9603D_EPON_CNT_RX_GATE, &gate);
	regmap_read(p->switch_regmap, RTL9603D_EPON_CNT_TX_REG_REQ, &reg_req);

	ana00 = readl(p->serdes + RTL9603D_WSDS_ANA_00);
	dig18 = readl(p->serdes + RTL9603D_WSDS_DIG_18);
	fben = readl(p->serdes + RTL9603D_WSDS_FORCE_BEN);
	rx = readl(p->serdes + RTL9603D_SDS_EXT_REG29);

	seq_printf(s, "mode %s\n", p->epon_mode ? "epon" : "gpon");
	seq_printf(s, "sds_cfg 0x%08x (mode=0x%02lx)\n", pon_ctrl,
		   (unsigned long)(pon_ctrl & RTL9603D_SERDES_PON_CTRL_MODE));
	seq_printf(s, "laser %u (auth=%u tx_dis_optic=%u burst_oe=%u dig18=0x%08x force_ben=0x%08x)\n",
		   p->laser_on, p->laser_auth,
		   !!(ana00 & RTL9603D_WSDS_ANA_00_TX_DIS_OPTIC),
		   !!(dig18 & RTL9603D_WSDS_DIG_18_BURST_OE), dig18, fben);
	seq_printf(s, "signal_detect %u\n", !!(rx & RTL9603D_SDS_EXT_REG29_SIGNAL));
	seq_printf(s, "rx_sync %u\n", !!(rx & RTL9603D_SDS_EXT_REG29_SYNC_BIT));
	seq_printf(s, "rx_sync_bit9 %u\n", !!(rx & RTL9603D_SDS_EXT_REG29_SYNC));
	seq_printf(s, "rx_state 0x%08x\n", rx);
	seq_printf(s, "oam_up %u loopback %u data_hold %u cdr_resets %u\n",
		   p->oam_up, p->loopback, p->data_hold, p->cdr_resets);

	for (i = 0; i < RTL9603D_EPON_LLIDS; i++) {
		u8 mac[ETH_ALEN];
		u16 llid;
		bool valid;

		rtl9603d_epon_llid_get(p, i, mac, &llid, &valid);
		seq_printf(s, "llid %u valid %u llid 0x%04x mac %pM flows %u\n",
			   i, valid, llid, mac, !!(p->llid_flows & BIT(i)));
	}

	seq_printf(s, "fec_cfg 0x%08x\n", fec);
	seq_printf(s, "rgstr1 0x%08x rgstr2 0x%08x intr 0x%08x\n", rg1, rg2, intr);
	seq_printf(s, "local_time 0x%08x sync_time 0x%08x laser_time 0x%08x\n",
		   local_t, sync_t, laser_t);
	seq_printf(s, "drift_dbg 0x%08x err2 0x%08x\n", drift, err2);
	seq_printf(s, "cnt_032e80 disc=%u fec_corr=%u fec_uncorr=%u crc8=%u\n",
		   disc, fec_c, fec_u, crc8);
	seq_printf(s, "cnt_032ea8 reg_ack=%u rpt0=%u gate0=%u reg_req=%u\n",
		   reg_ack, rpt, gate, reg_req);
	seq_printf(s, "oam_rx=%u oam_rx_drop=%u oam_tx=%u oam_tx_drop=%u gate_rx=%u reg_done=%u dereg=%u refused=%u\n",
		   atomic_read(&p->cnt_oam_rx), atomic_read(&p->cnt_oam_rx_drop),
		   atomic_read(&p->cnt_oam_tx), atomic_read(&p->cnt_oam_tx_drop),
		   atomic_read(&p->cnt_gate_rx), p->cnt_reg_done,
		   p->cnt_dereg, p->cnt_refused);
	{
		u32 om0 = 0, om1 = 0, oen = 0, op = 0, omx = 0, rma2 = 0;

		regmap_read(p->switch_regmap, RTL9603D_STAT_PORT_OAM_MIB(RTL9603D_PORT_PON), &om0);
		regmap_read(p->switch_regmap, RTL9603D_STAT_PORT_OAM_MIB(RTL9603D_PORT_PON) + 4, &om1);
		regmap_read(p->switch_regmap, RTL9603D_OAM_EN, &oen);
		regmap_read(p->switch_regmap, RTL9603D_OAM_PARSER, &op);
		regmap_read(p->switch_regmap, RTL9603D_OAM_MUX, &omx);
		regmap_read(p->switch_regmap, RTL9603D_RMA_CTRL02, &rma2);
		seq_printf(s, "oam_mib_p4 w0=%u w1=%u oam_en=0x%x parser=0x%x mux=0x%x rma02=0x%x tx_tag2=0x%04x tx_sid=%d\n",
			   om0, om1, oen, op, omx, rma2, p->oam_tx_tag2, p->oam_tx_sid_override);
	}
	if (p->pbo_ready && p->pbo) {
		u32 us_pool = readl(p->pbo + RTL9603D_PBO_US_POOL_USED);
		u32 ds_pool = readl(p->pbo + RTL9603D_PBO_DS_POOL_USED);

		seq_printf(s, "pbo_sidvalid0 0x%08x ponip_us 0x%08x ponip_ds 0x%08x sid2qid_0=0x%08x sid2qid_2=0x%08x qmap0=0x%08x tcont_en=0x%08x\n",
			   readl(p->pbo + RTL9603D_PBO_US_SIDVALID),
			   readl(p->pbo + RTL9603D_PBO_US_CTRL),
			   readl(p->pbo + RTL9603D_PBO_DS_CTRL),
			   readl(p->pbo + RTL9603D_PBO_US_SID2QID),
			   readl(p->pbo + RTL9603D_PBO_US_SID2QID + 8),
			   readl(p->pbo + RTL9603D_PBO_US_SCH_QMAP(0)),
			   readl(p->pbo + RTL9603D_PBO_US_TCONT_EN));
		seq_printf(s, "pbo_pool us=0x%08x(sram=%u,dram=%u,vld=%u) ds=0x%08x us_stat=0x%08x ds_stat=0x%08x sch_ctl=0x%08x wfq0=0x%08x\n",
			   us_pool,
			   us_pool & (u32)RTL9603D_PBO_POOL_SRAM_MASK,
			   (us_pool & (u32)RTL9603D_PBO_POOL_DRAM_MASK) >> 16,
			   !!(us_pool & RTL9603D_PBO_POOL_PIPE_VLD),
			   ds_pool,
			   readl(p->pbo + RTL9603D_PBO_US_STAT),
			   readl(p->pbo + RTL9603D_PBO_DS_STAT),
			   readl(p->pbo + RTL9603D_PBO_US_SCH_CTRL),
			   readl(p->pbo + RTL9603D_PBO_US_WFQ_TYPE(0)));
	}
	rtl9603d_seq_gpio_regs(s, p);
	rtl9603d_seq_ben_cfg(s, p);
	mutex_unlock(&p->lock);
	return 0;
}
DEFINE_SHOW_ATTRIBUTE(rtl9603d_epon_status);

static ssize_t rtl9603d_mode_read(struct file *file, char __user *ubuf,
				  size_t count, loff_t *ppos)
{
	struct rtl9603d_pon *p = file->private_data;
	const char *s = p->epon_mode ? "epon\n" : "gpon\n";

	return simple_read_from_buffer(ubuf, count, ppos, s, strlen(s));
}

static ssize_t rtl9603d_mode_write(struct file *file, const char __user *ubuf,
				   size_t count, loff_t *ppos)
{
	struct rtl9603d_pon *p = file->private_data;
	char buf[16];
	int err;

	(void)ppos;
	if (count >= sizeof(buf))
		return -EINVAL;
	if (copy_from_user(buf, ubuf, count))
		return -EFAULT;
	buf[count] = '\0';

	mutex_lock(&p->lock);
	if (sysfs_streq(buf, "epon"))
		err = p->epon_mode ? 0 : rtl9603d_apply_mode(p, true, true);
	else if (sysfs_streq(buf, "gpon"))
		err = !p->epon_mode ? 0 : rtl9603d_apply_mode(p, false, true);
	else
		err = -EINVAL;
	mutex_unlock(&p->lock);

	return err ?: (ssize_t)count;
}

static const struct file_operations rtl9603d_mode_fops = {
	.owner = THIS_MODULE,
	.open = simple_open,
	.read = rtl9603d_mode_read,
	.write = rtl9603d_mode_write,
	.llseek = default_llseek,
};

static ssize_t rtl9603d_epon_mac_read(struct file *file, char __user *ubuf,
				      size_t count, loff_t *ppos)
{
	struct rtl9603d_pon *p = file->private_data;
	u8 mac[ETH_ALEN];
	char buf[24];
	int len;

	rtl9603d_epon_llid_get(p, 0, mac, NULL, NULL);
	len = scnprintf(buf, sizeof(buf), "%pM\n", mac);
	return simple_read_from_buffer(ubuf, count, ppos, buf, len);
}

static ssize_t rtl9603d_epon_mac_write(struct file *file,
				       const char __user *ubuf,
				       size_t count, loff_t *ppos)
{
	struct rtl9603d_pon *p = file->private_data;
	char buf[32], hex[13];
	u8 mac[ETH_ALEN];
	size_t i, j = 0;
	int err;

	(void)ppos;
	if (count >= sizeof(buf))
		return -EINVAL;
	if (copy_from_user(buf, ubuf, count))
		return -EFAULT;
	buf[count] = '\0';

	for (i = 0; buf[i] && j < 12; i++) {
		if (buf[i] == ':' || buf[i] == '-' || buf[i] == '\n' ||
		    buf[i] == '\r' || buf[i] == ' ')
			continue;
		hex[j++] = buf[i];
	}
	if (j != 12)
		return -EINVAL;
	hex[12] = '\0';
	if (hex2bin(mac, hex, ETH_ALEN))
		return -EINVAL;

	{
		bool changed = false;

		mutex_lock(&p->lock);
		err = rtl9603d_epon_llid_mac_set(p, 0, mac, &changed);
		mutex_unlock(&p->lock);
		if (!err && changed)
			dev_info(p->dev, "EPON LLID0 MAC set to %pM (no MAC_KEY lock)\n", mac);
	}
	return err ?: (ssize_t)count;
}

static const struct file_operations rtl9603d_epon_mac_fops = {
	.owner = THIS_MODULE,
	.open = simple_open,
	.read = rtl9603d_epon_mac_read,
	.write = rtl9603d_epon_mac_write,
	.llseek = default_llseek,
};

static ssize_t rtl9603d_laser_read(struct file *file, char __user *ubuf,
				   size_t count, loff_t *ppos)
{
	struct rtl9603d_pon *p = file->private_data;
	const char *s = p->laser_on ? "1\n" : "0\n";

	return simple_read_from_buffer(ubuf, count, ppos, s, strlen(s));
}

static ssize_t rtl9603d_laser_write(struct file *file, const char __user *ubuf,
				    size_t count, loff_t *ppos)
{
	struct rtl9603d_pon *p = file->private_data;
	const char *fault = NULL;
	char buf[16];
	bool want_on, want_off, telemetry_err = false;
	int err = 0;

	(void)ppos;
	if (count >= sizeof(buf))
		return -EINVAL;
	if (copy_from_user(buf, ubuf, count))
		return -EFAULT;
	buf[count] = '\0';

	want_off = sysfs_streq(buf, "0") || sysfs_streq(buf, "off");
	want_on = sysfs_streq(buf, "enable") || sysfs_streq(buf, "1");
	if (!want_off && !want_on)
		return -EINVAL;
	if (want_on)
		fault = rtl9603d_check_ddm_before_enable(p, &telemetry_err);

	mutex_lock(&p->lock);
	if (want_off)
		rtl9603d_laser_force_off(p);
	else
		err = rtl9603d_laser_try_enable(p, fault, telemetry_err, false,
						"explicit debugfs; ensure fiber attached");
	mutex_unlock(&p->lock);
	return err ?: (ssize_t)count;
}

static const struct file_operations rtl9603d_laser_fops = {
	.owner = THIS_MODULE,
	.open = simple_open,
	.read = rtl9603d_laser_read,
	.write = rtl9603d_laser_write,
	.llseek = default_llseek,
};

static ssize_t rtl9603d_cdr_reset_write(struct file *file,
					const char __user *ubuf,
					size_t count, loff_t *ppos)
{
	struct rtl9603d_pon *p = file->private_data;

	(void)ubuf; (void)ppos;
	mutex_lock(&p->lock);
	rtl9603d_cdr_reset(p);
	p->cdr_resets++;
	mutex_unlock(&p->lock);
	return (ssize_t)count;
}

static int rtl9603d_serdes_show(struct seq_file *s, void *unused)
{
	struct rtl9603d_pon *p = s->private;
	static const u32 offs[] = {
		0x000, 0x030, 0x034, 0x038, 0x03c, 0x090, 0x0a4, 0x0e4,
		0x4c0, 0x500, 0x508, 0x584, 0x58c, 0x5a4, 0x5ac, 0x5b0,
		0x5c4, 0x5d0, 0x5d4, 0x5d8, 0x5e8, 0x5ec,
		0x780, 0x784, 0x788, 0x78c, 0x790, 0x794, 0x798,
		0x800, 0x804, 0x808, 0x81c,
		0xa18, 0xa1c, 0xa30, 0xa34, 0xa3c, 0xa40, 0xa74, 0xc00,
	};
	unsigned int i;

	(void)unused;
	for (i = 0; i < ARRAY_SIZE(offs); i++)
		seq_printf(s, "0x%03x: 0x%08x\n", offs[i],
			   readl(p->serdes + offs[i]));
	return 0;
}
DEFINE_SHOW_ATTRIBUTE(rtl9603d_serdes);

static int rtl9603d_pbo_init(struct rtl9603d_pon *p);

static int rtl9603d_pbo_enable_clk_and_init(struct rtl9603d_pon *p)
{
	u32 block_en;

	/* RTL9607C rev B/C: enable both BIT(5) and BIT(25) of 0x1800063c before PBO MMIO. */
	block_en = readl(p->sysctl + RTL9603D_SYSCTL_BLOCK_EN);
	if (!(block_en & BIT(5))) {
		block_en |= BIT(5);
		writel(block_en, p->sysctl + RTL9603D_SYSCTL_BLOCK_EN);
		usleep_range(50, 100);
	}
	if ((block_en & RTL9603D_SYSCTL_BLOCK_EN_PKTBUF) !=
	    RTL9603D_SYSCTL_BLOCK_EN_PKTBUF) {
		block_en |= RTL9603D_SYSCTL_BLOCK_EN_PKTBUF;
		writel(block_en, p->sysctl + RTL9603D_SYSCTL_BLOCK_EN);
		usleep_range(50, 100);
		block_en = readl(p->sysctl + RTL9603D_SYSCTL_BLOCK_EN);
	}
	p->pktbuf_on = (block_en & RTL9603D_SYSCTL_BLOCK_EN_PKTBUF) ==
		       RTL9603D_SYSCTL_BLOCK_EN_PKTBUF;
	if (!p->pktbuf_on)
		return -ENODEV;
	return rtl9603d_pbo_init(p);
}

static ssize_t rtl9603d_pbo_init_write(struct file *file,
				       const char __user *ubuf,
				       size_t count, loff_t *ppos)
{
	struct rtl9603d_pon *p = file->private_data;
	int err;

	(void)ubuf; (void)ppos;
	mutex_lock(&p->lock);
	err = rtl9603d_pbo_enable_clk_and_init(p);
	if (!err)
		rtl9603d_pbo_wedge_reset(&p->pbo_wedge);
	mutex_unlock(&p->lock);
	if (err)
		dev_warn(p->dev, "runtime pbo_init failed: %d\n", err);
	else
		dev_info(p->dev, "runtime pbo_init succeeded (laser stays %u)\n", p->laser_on);
	return err ? err : (ssize_t)count;
}

static const struct file_operations rtl9603d_pbo_init_fops = {
	.owner = THIS_MODULE,
	.open  = simple_open,
	.write = rtl9603d_pbo_init_write,
	.llseek = noop_llseek,
};

static ssize_t rtl9603d_epon_init_write(struct file *file,
					const char __user *ubuf,
					size_t count, loff_t *ppos)
{
	struct rtl9603d_pon *p = file->private_data;
	int err;

	(void)ubuf; (void)ppos;
	mutex_lock(&p->lock);
	err = rtl9603d_epon_hw_init(p);
	if (!err && p->epon_mode && !p->removing)
		schedule_delayed_work(&p->epon_work,
				      msecs_to_jiffies(EPON_WATCH_FAST_MS));
	mutex_unlock(&p->lock);
	return err ? err : (ssize_t)count;
}

static ssize_t rtl9603d_txdis_write(struct file *file, const char __user *ubuf,
				    size_t count, loff_t *ppos)
{
	struct rtl9603d_pon *p = file->private_data;
	char buf[16];
	u32 v;
	bool is_force1;

	(void)ppos;
	if (count >= sizeof(buf))
		return -EINVAL;
	if (copy_from_user(buf, ubuf, count))
		return -EFAULT;
	buf[count] = '\0';

	is_force1 = sysfs_streq(buf, "force1");
	mutex_lock(&p->lock);
	if (!is_force1 && p->tx_tripped) {
		mutex_unlock(&p->lock);
		return -EPERM;
	}
	v = readl(p->serdes + RTL9603D_WSDS_DIG_18);
	if (sysfs_streq(buf, "force0")) {
		v = (v & ~(RTL9603D_WSDS_DIG_18_FRC_TX_DIS_INV |
			   RTL9603D_WSDS_DIG_18_FRC_TX_DIS_MASK)) |
		    RTL9603D_WSDS_DIG_18_FRC_TX_DIS_ON |
		    RTL9603D_WSDS_DIG_18_TX_DIS_OPTIC_OE;
	} else if (sysfs_streq(buf, "force0_inv")) {
		v = (v & ~RTL9603D_WSDS_DIG_18_FRC_TX_DIS_MASK) |
		    RTL9603D_WSDS_DIG_18_FRC_TX_DIS_INV |
		    RTL9603D_WSDS_DIG_18_FRC_TX_DIS_ON |
		    RTL9603D_WSDS_DIG_18_TX_DIS_OPTIC_OE;
	} else if (is_force1) {
		v = (v & ~RTL9603D_WSDS_DIG_18_FRC_TX_DIS_INV) |
		    RTL9603D_WSDS_DIG_18_FRC_TX_DIS_OFF |
		    RTL9603D_WSDS_DIG_18_TX_DIS_OPTIC_OE;
	} else if (sysfs_streq(buf, "auto")) {
		v &= ~(RTL9603D_WSDS_DIG_18_FRC_TX_DIS_INV |
		       RTL9603D_WSDS_DIG_18_FRC_TX_DIS_MASK |
		       RTL9603D_WSDS_DIG_18_TX_DIS_OPTIC_OE);
	} else {
		mutex_unlock(&p->lock);
		return -EINVAL;
	}
	writel(v, p->serdes + RTL9603D_WSDS_DIG_18);
	mutex_unlock(&p->lock);
	return (ssize_t)count;
}

static const struct file_operations rtl9603d_txdis_fops = {
	.owner = THIS_MODULE,
	.open = simple_open,
	.write = rtl9603d_txdis_write,
	.llseek = noop_llseek,
};

static const struct file_operations rtl9603d_epon_init_fops = {
	.owner = THIS_MODULE,
	.open = simple_open,
	.write = rtl9603d_epon_init_write,
	.llseek = noop_llseek,
};

static const struct file_operations rtl9603d_cdr_reset_fops = {
	.owner = THIS_MODULE,
	.open = simple_open,
	.write = rtl9603d_cdr_reset_write,
	.llseek = noop_llseek,
};

static ssize_t rtl9603d_reg_req_write(struct file *file,
				      const char __user *ubuf,
				      size_t count, loff_t *ppos)
{
	struct rtl9603d_pon *p = file->private_data;

	(void)ubuf; (void)ppos;
	mutex_lock(&p->lock);
	if (!p->epon_mode || !p->laser_on) {
		mutex_unlock(&p->lock);
		return -ENOLINK;
	}
	rtl9603d_epon_hw_register(p, 0);
	mutex_unlock(&p->lock);
	return (ssize_t)count;
}

static const struct file_operations rtl9603d_reg_req_fops = {
	.owner = THIS_MODULE,
	.open = simple_open,
	.write = rtl9603d_reg_req_write,
	.llseek = noop_llseek,
};

static int rtl9603d_omci_tx(struct pon_omci_port *port, struct sk_buff *skb)
{
	(void)port;
	(void)skb;
	/* pon_core caller owns and frees skb on non-zero return. */
	return -ENOLINK;
}

static const struct pon_omci_port_ops rtl9603d_omci_ops = {
	.tx = rtl9603d_omci_tx,
};

static void rtl9603d_pbo_rmw(struct rtl9603d_pon *p, u32 off, u32 mask, u32 val);

static void rtl9603d_pbo_gmii_disable(struct rtl9603d_pon *p, bool cold_init)
{
	rtl9603d_pbo_rmw(p, RTL9603D_PBO_US_DMA_CTRL,
			 RTL9603D_PBO_IO_GMII_EN_MASK, 0);
	rtl9603d_pbo_rmw(p, RTL9603D_PBO_DS_DMA_CTRL,
			 RTL9603D_PBO_IO_GMII_EN_MASK, 0);
	rtl9603d_pbo_rmw(p, RTL9603D_PBO_US_CTRL, RTL9603D_PBO_CTL_PBUF_EN, 0);
	rtl9603d_pbo_rmw(p, RTL9603D_PBO_DS_CTRL, RTL9603D_PBO_CTL_PBUF_EN, 0);
	if (cold_init) {
		writel(RTL9603D_PBO_IO_CMD_0_US_SDK_VAL &
		       ~RTL9603D_PBO_IO_GMII_EN_MASK,
		       p->pbo + RTL9603D_PBO_US_DMA_CTRL);
		writel(RTL9603D_PBO_IO_CMD_0_DS_SDK_VAL &
		       ~RTL9603D_PBO_IO_GMII_EN_MASK,
		       p->pbo + RTL9603D_PBO_DS_DMA_CTRL);
	}
}

static void rtl9603d_pbo_program_base(struct rtl9603d_pon *p)
{
	u32 us_fec = 0;

	if (p->pbo_ready)
		us_fec = readl(p->pbo + RTL9603D_PBO_US_CTRL) &
			 RTL9603D_PBO_CTL_US_FEC_ON;

	writel((u32)p->pbo_us_phys, p->pbo + RTL9603D_PBO_US_DRAM_BASE);
	writel((u32)p->pbo_ds_phys, p->pbo + RTL9603D_PBO_DS_DRAM_BASE);
	writel(RTL9603D_PBO_CTL_STOP_RXC_EN | us_fec |
	       (p->epon_mode ? RTL9603D_PBO_CTL_EPON_MODE : 0),
	       p->pbo + RTL9603D_PBO_US_CTRL);
	rtl9603d_pbo_rmw(p, RTL9603D_PBO_DS_CTRL,
			 RTL9603D_PBO_CTL_EPON_MODE | RTL9603D_PBO_CTL_PBUF_EN,
			 p->epon_mode ? RTL9603D_PBO_CTL_EPON_MODE : 0);
}

static int rtl9603d_pbo_wait_init_done(struct rtl9603d_pon *p, const char *tag)
{
	u32 us_stat = 0, ds_stat = 0;
	int err_us, err_ds;

	err_us = readl_poll_timeout(p->pbo + RTL9603D_PBO_US_STAT, us_stat,
				    us_stat & RTL9603D_PBO_STAT_INIT_DONE,
				    50, 50000);
	err_ds = readl_poll_timeout(p->pbo + RTL9603D_PBO_DS_STAT, ds_stat,
				    ds_stat & RTL9603D_PBO_STAT_INIT_DONE,
				    50, 50000);
	if (err_us || err_ds) {
		p->pbo_ready = false;
		dev_warn(p->dev, "%s timeout: us=0x%08x ds=0x%08x\n",
			 tag, us_stat, ds_stat);
		rtl9603d_tx_safety_cutoff(p, "pbo_init_timeout");
		return err_us ?: err_ds;
	}
	return 0;
}

static void rtl9603d_pbo_apply_sdk_mac_cfg(struct rtl9603d_pon *p)
{
	rtl9603d_pbo_rmw(p, RTL9603D_PBO_US_MAC_CFG,
			 RTL9603D_PBO_CFG_SDK_BITS, RTL9603D_PBO_CFG_SDK_BITS);
	rtl9603d_pbo_rmw(p, RTL9603D_PBO_DS_MAC_CFG,
			 RTL9603D_PBO_CFG_SDK_BITS, RTL9603D_PBO_CFG_SDK_BITS);
	writel(RTL9603D_PBO_TX_CFG_SDK_VAL, p->pbo + RTL9603D_PBO_US_TX_CFG);
	rtl9603d_pbo_rmw(p, RTL9603D_PBO_US_RX_CFG,
			 RTL9603D_PBO_RX_AER, RTL9603D_PBO_RX_AER);
	writel(RTL9603D_PBO_TX_CFG_SDK_VAL, p->pbo + RTL9603D_PBO_DS_TX_CFG);
	rtl9603d_pbo_rmw(p, RTL9603D_PBO_DS_RX_CFG,
			 RTL9603D_PBO_RX_AER, RTL9603D_PBO_RX_AER);
}

static int rtl9603d_pbo_post_cold_init(struct rtl9603d_pon *p)
{
	bool valid = false;
	int err;

	/* Track OAM (flow 8), data (0..7), data0 (0), and SIDs 9..127 in groups 0..3. */
	writel(BIT(rtl9603d_epon_oam_flow(0)),
	       p->pbo + RTL9603D_PBO_US_CNT_MASK(0));
	writel(0xffU, p->pbo + RTL9603D_PBO_US_CNT_MASK(1));
	writel(BIT(0), p->pbo + RTL9603D_PBO_US_CNT_MASK(2));
	writel(0xfffffe00U, p->pbo + RTL9603D_PBO_US_CNT_MASK(3) + 0);
	writel(0xffffffffU, p->pbo + RTL9603D_PBO_US_CNT_MASK(3) + 4);
	writel(0xffffffffU, p->pbo + RTL9603D_PBO_US_CNT_MASK(3) + 8);
	writel(0xffffffffU, p->pbo + RTL9603D_PBO_US_CNT_MASK(3) + 12);

	p->pbo_ready = true;
	rtl9603d_pbo_us_sched_reset(p);
	err = rtl9603d_pbo_mode_apply(p);
	if (err) {
		p->pbo_ready = false;
		return err;
	}
	if (p->epon_mode && (p->llid_flows & BIT(0)) && !p->data_hold) {
		rtl9603d_epon_llid_get(p, 0, NULL, NULL, &valid);
		if (valid)
			rtl9603d_epon_llid_flows(p, 0, true);
	}
	return 0;
}

static void rtl9603d_pbo_gmii_enable(struct rtl9603d_pon *p, bool cold_init)
{
	if (cold_init) {
		writel(RTL9603D_PBO_IO_CMD_0_US_SDK_VAL,
		       p->pbo + RTL9603D_PBO_US_DMA_CTRL);
		writel(RTL9603D_PBO_IO_CMD_0_DS_SDK_VAL,
		       p->pbo + RTL9603D_PBO_DS_DMA_CTRL);
		return;
	}
	rtl9603d_pbo_rmw(p, RTL9603D_PBO_US_DMA_CTRL,
			 RTL9603D_PBO_IO_GMII_EN_MASK,
			 RTL9603D_PBO_IO_GMII_EN_MASK);
	rtl9603d_pbo_rmw(p, RTL9603D_PBO_DS_DMA_CTRL,
			 RTL9603D_PBO_IO_GMII_EN_MASK,
			 RTL9603D_PBO_IO_GMII_EN_MASK);
}

/*
 * Shared RTL9607C SDK PBO init/reset sequence (docs/PBO_8100_DEBUG.md,
 * dal_rtl9607c_pbo.c:2466-2772). Leaves PROBE_SELECT_US/DS bit 6 out of the
 * reset path because R_DBG_FUNC_SEL is unverified for burst-wedge prevention
 * and pbo_diag "sdk" recovered hardware without touching it.
 */
static int rtl9603d_pbo_sdk_reset(struct rtl9603d_pon *p, bool cold_init)
{
	int err;

	if (!p->pbo)
		return -ENODEV;

	rtl9603d_pbo_gmii_disable(p, cold_init);
	if (cold_init)
		rtl9603d_pbo_program_base(p);

	writel(RTL9603D_PBO_USFIFO_SDK_VAL, p->pbo + RTL9603D_PBO_US_FIFO_CFG);
	rtl9603d_pbo_rmw(p, RTL9603D_PBO_US_CTRL, RTL9603D_PBO_CTL_PBUF_EN,
			 RTL9603D_PBO_CTL_PBUF_EN);
	rtl9603d_pbo_rmw(p, RTL9603D_PBO_DS_CTRL, RTL9603D_PBO_CTL_PBUF_EN,
			 RTL9603D_PBO_CTL_PBUF_EN);

	err = rtl9603d_pbo_wait_init_done(p, cold_init ? "PBO init" : "pbo_diag sdk");
	if (err)
		return err;

	rtl9603d_pbo_apply_sdk_mac_cfg(p);
	/* Restore CNT_MASK, scheduler, SID2QID/SIDVALID, and active LLID0 flows. */
	err = rtl9603d_pbo_post_cold_init(p);
	if (err)
		return err;
	rtl9603d_pbo_gmii_enable(p, cold_init);
	return 0;
}

static int rtl9603d_pbo_init(struct rtl9603d_pon *p)
{
	if (!p->pktbuf_on || !p->pbo || !p->pbo_us_phys || !p->pbo_ds_phys)
		return -ENODEV;
	return rtl9603d_pbo_sdk_reset(p, true);
}

static void rtl9603d_oam_dump_entry(struct seq_file *s,
				    const struct rtl9603d_oam_log_entry *e,
				    bool is_tx)
{
	const u8 *d = e->data;
	u16 flags, pdu_sz, rev;
	u8 code;
	u32 off = 18;

	if (is_tx)
		seq_printf(s, "TX #%u @%ums len=%u sid=%u tag2=0x%04x",
			   e->seq, e->ts_ms, e->len, e->sid, e->tag2);
	else
		seq_printf(s, "RX #%u @%ums len=%u sid=%u rsn=%u",
			   e->seq, e->ts_ms, e->len, e->sid, e->reason);

	if (e->len >= 18) {
		flags = ((u16)d[15] << 8) | d[16];
		code = d[17];
		seq_printf(s, " flags=0x%04x code=0x%02x sa=%pM",
			   flags, code, d + 6);
		if (code == 0x00) {
			while (off + 2 <= OAM_DUMP_BYTES && off + 2 <= e->len) {
				u8 t = d[off];
				u8 l = d[off + 1];

				if (t == 0x00 || l < 2 || off + l > OAM_DUMP_BYTES)
					break;
				if ((t == 0x01 || t == 0x02) && l == 16) {
					rev = ((u16)d[off + 3] << 8) | d[off + 4];
					pdu_sz = ((u16)d[off + 7] << 8) | d[off + 8];
					seq_printf(s, " %s(v=%u rev=%u st=0x%02x cfg=0x%02x pdu=%u oui=%02x:%02x:%02x vnd=%02x%02x%02x%02x)",
						   t == 0x01 ? "loc" : "rem",
						   d[off + 2], rev, d[off + 5], d[off + 6], pdu_sz,
						   d[off + 9], d[off + 10], d[off + 11],
						   d[off + 12], d[off + 13], d[off + 14], d[off + 15]);
				} else if (t == 0xfe && l >= 5) {
					seq_printf(s, " org(oui=%02x:%02x:%02x l=%u)",
						   d[off + 2], d[off + 3], d[off + 4], l);
				}
				off += l;
			}
		}
	}
	seq_putc(s, '\n');
	seq_printf(s, "  00: %32ph\n", d);
	seq_printf(s, "  32: %32ph\n", d + 32);
}

static void rtl9603d_oam_dump_audit(struct seq_file *s, struct rtl9603d_pon *p)
{
	u32 opt = 0, qset = 0, w2 = 0, group;

	if (p->switch_regmap &&
	    !regmap_read(p->switch_regmap, 0x036188U, &opt) &&
	    !regmap_read(p->switch_regmap, 0x036114U, &qset))
		seq_printf(s, "audit: dis_rpt=%u qset_mac=%u qset_pbo=%u report_mode=%08x\n",
			   !!(opt & BIT(18)), qset & 7U,
			   readl(p->pbo + 0x01c4U) & 7U,
			   readl(p->pbo + 0x09e4U));
	if (p->switch_regmap &&
	    !regmap_read(p->switch_regmap,
			 RTL9603D_EPON_LLID_ENTRY(0) + 8U, &w2))
		seq_printf(s, "audit: valid=%u timer=%u timeout=%u\n",
			   !!(w2 & RTL9603D_EPON_LLID_W2_VALID),
			   (u32)((w2 & RTL9603D_EPON_LLID_W2_RPT_TIMER) >> 16),
			   !!(w2 & RTL9603D_EPON_LLID_W2_RPT_TIMEOUT));
	else
		seq_puts(s, "audit: llid_read_failed\n");
	for (group = 0; group < 3; group++) {
		void __iomem *m = p->pbo + RTL9603D_PBO_US_CNT_MASK(group);

		seq_printf(s, "audit: mask%u=%08x %08x %08x %08x\n",
			   group, readl(m), readl(m + 4),
			   readl(m + 8), readl(m + 12));
	}
	seq_printf(s, "audit: g4_good=%u g4_bad=%u g4_tx=%u g4_rx=%u\n",
		   readl(p->pbo + RTL9603D_PBO_US_RX_GOOD_CNT + 16),
		   readl(p->pbo + RTL9603D_PBO_US_RX_BAD_CNT + 16),
		   readl(p->pbo + RTL9603D_PBO_US_TX_SID_CNT + 16),
		   readl(p->pbo + RTL9603D_PBO_US_RX_SID_CNT + 16));
	seq_printf(s, "audit: sid2qid64_75=%08x %08x %08x\n",
		   readl(p->pbo + RTL9603D_PBO_US_SID2QID + 64),
		   readl(p->pbo + RTL9603D_PBO_US_SID2QID + 68),
		   readl(p->pbo + RTL9603D_PBO_US_SID2QID + 72));
}

static void rtl9603d_oam_dump_cf_dbg(struct seq_file *s, struct rtl9603d_pon *p)
{
	u32 cf_cfg = 0, cf_en = 0, sidmap = 0;

	if (p->switch_regmap) {
		regmap_read(p->switch_regmap, RTL9603D_SW_CF_CFG, &cf_cfg);
		regmap_read(p->switch_regmap, RTL9603D_SW_CF_EN, &cf_en);
		regmap_read(p->switch_regmap, RTL9603D_EPON_LLID_SIDMAP_CTRL, &sidmap);
	}
	if (p->pbo_ready && p->pbo) {
		seq_printf(s, "cf_dbg: cf_cfg=0x%08x cf_en=0x%08x sidmap=0x%08x probe_us=0x%08x probe_ds=0x%08x\n",
			   cf_cfg, cf_en, sidmap,
			   readl(p->pbo + RTL9603D_PBO_US_PROBE_SEL),
			   readl(p->pbo + RTL9603D_PBO_DS_PROBE_SEL));
		return;
	}
	seq_printf(s, "cf_dbg: cf_cfg=0x%08x cf_en=0x%08x sidmap=0x%08x probe_us=n/a probe_ds=n/a\n",
		   cf_cfg, cf_en, sidmap);
}

static u32 rtl9603d_oam_ring_snapshot(const struct rtl9603d_oam_log_entry *ring,
				      u32 seq, u32 valid,
				      struct rtl9603d_oam_log_entry *out)
{
	u32 count = min_t(u32, valid, OAM_DUMP_SLOTS);
	u32 start = (u32)(seq - count);
	u32 off;

	for (off = 0; off < count; off++)
		out[off] = ring[(u32)(start + off) % OAM_DUMP_SLOTS];
	return count;
}

static void rtl9603d_oam_dump_ring(struct seq_file *s, struct rtl9603d_pon *p,
				   bool is_tx,
				   struct rtl9603d_oam_log_entry *snap)
{
	const struct rtl9603d_oam_log_entry *ring;
	unsigned long flags;
	u32 seq, count, i;

	spin_lock_irqsave(&p->oam_log_lock, flags);
	if (is_tx) {
		ring = p->oam_tx_log;
		seq = p->oam_tx_seq;
		count = p->oam_tx_valid;
	} else {
		ring = p->oam_rx_log;
		seq = p->oam_rx_seq;
		count = p->oam_rx_valid;
	}
	count = rtl9603d_oam_ring_snapshot(ring, seq, count, snap);
	spin_unlock_irqrestore(&p->oam_log_lock, flags);

	seq_printf(s, "=== LAST %s (%u total) ===\n", is_tx ? "TX" : "RX", seq);
	for (i = 0; i < count; i++) {
		if (snap[i].valid)
			rtl9603d_oam_dump_entry(s, &snap[i], is_tx);
	}
}

static int rtl9603d_oam_dump_show(struct seq_file *s, void *unused)
{
	struct rtl9603d_pon *p = s->private;
	struct rtl9603d_oam_log_entry *snap;
	u32 rma1 = 0, rma2 = 0, op = 0, omx = 0, oen = 0, opr = 0;
	u32 cti = 0, cta = 0, om0 = 0, om1 = 0, txctl = 0, mpcp = 0;

	(void)unused;
	mutex_lock(&p->lock);
	regmap_read(p->switch_regmap, RTL9603D_RMA_CTRL01, &rma1);
	regmap_read(p->switch_regmap, RTL9603D_RMA_CTRL02, &rma2);
	regmap_read(p->switch_regmap, RTL9603D_OAM_PARSER, &op);
	regmap_read(p->switch_regmap, RTL9603D_OAM_MUX, &omx);
	regmap_read(p->switch_regmap, RTL9603D_OAM_EN, &oen);
	regmap_read(p->switch_regmap, RTL9603D_OAM_CTRL_0, &opr);
	regmap_read(p->switch_regmap, RTL9603D_CPU_TAG_INSERT_CTRL, &cti);
	regmap_read(p->switch_regmap, RTL9603D_CPU_TAG_AWARE_CTRL, &cta);
	regmap_read(p->switch_regmap, RTL9603D_STAT_PORT_OAM_MIB(RTL9603D_PORT_PON), &om0);
	regmap_read(p->switch_regmap, RTL9603D_STAT_PORT_OAM_MIB(RTL9603D_PORT_PON) + 4, &om1);
	regmap_read(p->switch_regmap, RTL9603D_EPON_TX_CTRL, &txctl);
	regmap_read(p->switch_regmap, RTL9603D_EPON_MPCP_CTR, &mpcp);

	seq_printf(s, "cfg: mode=%s epon_mac=%pM oam_up=%u tx_tag2=0x%04x tx_sid=%d\n",
		   p->epon_mode ? "epon" : "gpon", p->epon_mac, p->oam_up,
		   p->oam_tx_tag2, p->oam_tx_sid_override);
	seq_printf(s, "sw:  rma01=0x%08x rma02=0x%08x parser=0x%08x mux=0x%08x en=0x%08x prio=0x%08x\n",
		   rma1, rma2, op, omx, oen, opr);
	seq_printf(s, "cpu: ctag_ins=0x%08x ctag_aware=0x%08x oam_mib_p4=w0:%u,w1:%u tx_ctl=0x%08x mpcp_ctr=0x%08x\n",
		   cti, cta, om0, om1, txctl, mpcp);
	seq_printf(s, "cnt: oam_rx=%u rx_drop=%u oam_tx=%u tx_drop=%u gate_rx=%u reg=%u dereg=%u ref=%u\n",
		   atomic_read(&p->cnt_oam_rx), atomic_read(&p->cnt_oam_rx_drop),
		   atomic_read(&p->cnt_oam_tx), atomic_read(&p->cnt_oam_tx_drop),
		   atomic_read(&p->cnt_gate_rx), p->cnt_reg_done,
		   p->cnt_dereg, p->cnt_refused);
	if (p->pbo_ready && p->pbo) {
		u32 us_pool = readl(p->pbo + RTL9603D_PBO_US_POOL_USED);
		u32 ds_pool = readl(p->pbo + RTL9603D_PBO_DS_POOL_USED);

		rtl9603d_oam_dump_audit(s, p);

		seq_printf(s, "pbo: us_ctl=0x%08x ds_ctl=0x%08x sidvalid0=0x%08x sch_ctl=0x%08x tcont_en=0x%08x\n",
			   readl(p->pbo + RTL9603D_PBO_US_CTRL),
			   readl(p->pbo + RTL9603D_PBO_DS_CTRL),
			   readl(p->pbo + RTL9603D_PBO_US_SIDVALID),
			   readl(p->pbo + RTL9603D_PBO_US_SCH_CTRL),
			   readl(p->pbo + RTL9603D_PBO_US_TCONT_EN));
		seq_printf(s, "pbo: sid2qid[0..15]=0x%08x 0x%08x 0x%08x 0x%08x\n",
			   readl(p->pbo + RTL9603D_PBO_US_SID2QID + 0),
			   readl(p->pbo + RTL9603D_PBO_US_SID2QID + 4),
			   readl(p->pbo + RTL9603D_PBO_US_SID2QID + 8),
			   readl(p->pbo + RTL9603D_PBO_US_SID2QID + 12));
		seq_printf(s, "pbo: qmap[0..7]=0x%08x 0x%08x cir0/8=0x%x/0x%x pir0/8=0x%x/0x%x glb_th=0x%08x rpv0=0x%08x\n",
			   readl(p->pbo + RTL9603D_PBO_US_SCH_QMAP(0)),
			   readl(p->pbo + RTL9603D_PBO_US_SCH_QMAP(4)),
			   readl(p->pbo + RTL9603D_PBO_US_CIR_RATE(0)),
			   readl(p->pbo + RTL9603D_PBO_US_CIR_RATE(8)),
			   readl(p->pbo + RTL9603D_PBO_US_PIR_RATE(0)),
			   readl(p->pbo + RTL9603D_PBO_US_PIR_RATE(8)),
			   readl(p->pbo + RTL9603D_PBO_US_SID_GLB_TH),
			   readl(p->pbo + RTL9603D_PBO_US_SID_RPV_TH(0)));
		seq_printf(s, "pbo: us_pool=0x%08x(sram=%u,dram=%u,vld=%u) ds_pool=0x%08x us_stat=0x%08x ds_stat=0x%08x\n",
			   us_pool,
			   us_pool & (u32)RTL9603D_PBO_POOL_SRAM_MASK,
			   (us_pool & (u32)RTL9603D_PBO_POOL_DRAM_MASK) >> 16,
			   !!(us_pool & RTL9603D_PBO_POOL_PIPE_VLD),
			   ds_pool,
			   readl(p->pbo + RTL9603D_PBO_US_STAT),
			   readl(p->pbo + RTL9603D_PBO_DS_STAT));
		seq_printf(s, "pbo: wfq_type0=0x%08x wfq_w0=0x%08x bw_thres=0x%08x dba_ifg=0x%08x dbg_us=0x%08x\n",
			   readl(p->pbo + RTL9603D_PBO_US_WFQ_TYPE(0)),
			   readl(p->pbo + RTL9603D_PBO_US_WFQ_WEIGHT(0)),
			   readl(p->pbo + RTL9603D_PBO_US_BW_THRES),
			   readl(p->pbo + RTL9603D_PBO_US_DBA_IFG),
			   readl(p->pbo + RTL9603D_PBO_US_DBG_CTRL));
		/* us_rx_good/us_tx_sid read group 0 (SID 8 OAM); pbo_g3 covers SIDs 9..127 incl. SID+64. */
		seq_printf(s, "pbo_cnt: us_rx_good=%u us_rx_err=%u us_rx_drop=%u us_tx_sid=%u ds_rx_err=%u ds_rx_drop=%u\n",
			   readl(p->pbo + RTL9603D_PBO_US_RX_GOOD_CNT),
			   readl(p->pbo + RTL9603D_PBO_US_RX_ERR_CNT),
			   readl(p->pbo + RTL9603D_PBO_US_RX_DROP_CNT),
			   readl(p->pbo + RTL9603D_PBO_US_TX_SID_CNT),
			   readl(p->pbo + RTL9603D_PBO_DS_RX_ERR_CNT),
			   readl(p->pbo + RTL9603D_PBO_DS_RX_DROP_CNT));
		seq_printf(s, "pbo_mac: fifo=0x%08x us_tx=0x%08x us_rx=0x%08x us_cfg=0x%08x ds_tx=0x%08x ds_rx=0x%08x ds_cfg=0x%08x\n",
			   readl(p->pbo + RTL9603D_PBO_US_FIFO_CFG),
			   readl(p->pbo + RTL9603D_PBO_US_TX_CFG),
			   readl(p->pbo + RTL9603D_PBO_US_RX_CFG),
			   readl(p->pbo + RTL9603D_PBO_US_MAC_CFG),
			   readl(p->pbo + RTL9603D_PBO_DS_TX_CFG),
			   readl(p->pbo + RTL9603D_PBO_DS_RX_CFG),
			   readl(p->pbo + RTL9603D_PBO_DS_MAC_CFG));
		seq_printf(s, "pbo_g012: good=%u,%u,%u bad=%u,%u,%u tx=%u,%u,%u rx=%u,%u,%u eob=%u\n",
			   readl(p->pbo + RTL9603D_PBO_US_RX_GOOD_CNT + 0),
			   readl(p->pbo + RTL9603D_PBO_US_RX_GOOD_CNT + 4),
			   readl(p->pbo + RTL9603D_PBO_US_RX_GOOD_CNT + 8),
			   readl(p->pbo + RTL9603D_PBO_US_RX_BAD_CNT + 0),
			   readl(p->pbo + RTL9603D_PBO_US_RX_BAD_CNT + 4),
			   readl(p->pbo + RTL9603D_PBO_US_RX_BAD_CNT + 8),
			   readl(p->pbo + RTL9603D_PBO_US_TX_SID_CNT + 0),
			   readl(p->pbo + RTL9603D_PBO_US_TX_SID_CNT + 4),
			   readl(p->pbo + RTL9603D_PBO_US_TX_SID_CNT + 8),
			   readl(p->pbo + RTL9603D_PBO_US_RX_SID_CNT + 0),
			   readl(p->pbo + RTL9603D_PBO_US_RX_SID_CNT + 4),
			   readl(p->pbo + RTL9603D_PBO_US_RX_SID_CNT + 8),
			   readl(p->pbo + RTL9603D_PBO_US_TX_EMPTY_EOB));
		seq_printf(s, "pbo_g3: good=%u bad=%u tx=%u rx=%u mask=0x%08x 0x%08x 0x%08x 0x%08x\n",
			   readl(p->pbo + RTL9603D_PBO_US_RX_GOOD_CNT + 12),
			   readl(p->pbo + RTL9603D_PBO_US_RX_BAD_CNT + 12),
			   readl(p->pbo + RTL9603D_PBO_US_TX_SID_CNT + 12),
			   readl(p->pbo + RTL9603D_PBO_US_RX_SID_CNT + 12),
			   readl(p->pbo + RTL9603D_PBO_US_CNT_MASK(3) + 0),
			   readl(p->pbo + RTL9603D_PBO_US_CNT_MASK(3) + 4),
			   readl(p->pbo + RTL9603D_PBO_US_CNT_MASK(3) + 8),
			   readl(p->pbo + RTL9603D_PBO_US_CNT_MASK(3) + 12));
		seq_printf(s, "pbo_sv: 0x%08x 0x%08x 0x%08x 0x%08x\n",
			   readl(p->pbo + RTL9603D_PBO_US_SIDVALID + 0),
			   readl(p->pbo + RTL9603D_PBO_US_SIDVALID + 4),
			   readl(p->pbo + RTL9603D_PBO_US_SIDVALID + 8),
			   readl(p->pbo + RTL9603D_PBO_US_SIDVALID + 12));
		seq_printf(s, "pbo_nic: ok=0x%08x err=0x%08x miss=0x%08x dsc=0x%08x runout=0x%08x io0=0x%08x io1=0x%08x\n",
			   readl(p->pbo + RTL9603D_PBO_US_PKT_OK_CNT),
			   readl(p->pbo + RTL9603D_PBO_US_PKT_ERR_CNT),
			   readl(p->pbo + RTL9603D_PBO_US_PKT_MISS_CNT),
			   readl(p->pbo + RTL9603D_PBO_US_DSC_CFG),
			   readl(p->pbo + RTL9603D_PBO_US_LIMIT),
			   readl(p->pbo + RTL9603D_PBO_US_DMA_CTRL),
			   readl(p->pbo + RTL9603D_PBO_US_DMA_PAGE_CFG));
	}
	{
		u32 aft = 0, ing = 0, vctl = 0, svctl = 0, pb45 = 0;
		u32 egr5 = 0, egr9 = 0, mlen5 = 0, txerr5 = 0, misc = 0;

		regmap_read(p->switch_regmap, RTL9603D_SW_VLAN_AFT, &aft);
		regmap_read(p->switch_regmap, RTL9603D_SW_VLAN_ING, &ing);
		regmap_read(p->switch_regmap, RTL9603D_SW_VLAN_CTRL, &vctl);
		regmap_read(p->switch_regmap, RTL9603D_SW_SVLAN_CTRL, &svctl);
		regmap_read(p->switch_regmap, RTL9603D_SW_VLAN_PB_VID(RTL9603D_PORT_PON), &pb45);
		regmap_read(p->switch_regmap, RTL9603D_SW_VLAN_EGR_TAG(RTL9603D_PORT_PON), &egr5);
		regmap_read(p->switch_regmap, RTL9603D_SW_VLAN_EGR_TAG(9), &egr9);
		regmap_read(p->switch_regmap, RTL9603D_SW_ACCEPT_MAX_LEN(RTL9603D_PORT_PON), &mlen5);
		regmap_read(p->switch_regmap, RTL9603D_SW_P_TX_ERR_CNT(RTL9603D_PORT_PON), &txerr5);
		regmap_read(p->switch_regmap, RTL9603D_SW_CFG_MAC_MISC, &misc);
		seq_printf(s, "sw_vlan: aft=0x%08x ing=0x%08x ctrl=0x%08x svlan=0x%08x pb45=0x%08x egr5=0x%x egr9=0x%x mlen5=%u txerr5=%u misc=0x%08x\n",
			   aft, ing, vctl, svctl, pb45, egr5, egr9, mlen5, txerr5, misc);
	}
	rtl9603d_oam_dump_cf_dbg(s, p);
	mutex_unlock(&p->lock);

	snap = kmalloc_array(OAM_DUMP_SLOTS, sizeof(*snap), GFP_KERNEL);
	if (!snap)
		return -ENOMEM;
	rtl9603d_oam_dump_ring(s, p, false, snap);
	rtl9603d_oam_dump_ring(s, p, true, snap);
	kfree(snap);
	return 0;
}
DEFINE_SHOW_ATTRIBUTE(rtl9603d_oam_dump);

static ssize_t rtl9603d_oam_tx_cfg_read(struct file *file, char __user *ubuf,
					size_t count, loff_t *ppos)
{
	struct rtl9603d_pon *p = file->private_data;
	char buf[40];
	int len = scnprintf(buf, sizeof(buf), "0x%04x %d\n",
			    p->oam_tx_tag2, p->oam_tx_sid_override);

	return simple_read_from_buffer(ubuf, count, ppos, buf, len);
}

static ssize_t rtl9603d_oam_tx_cfg_write(struct file *file,
					 const char __user *ubuf,
					 size_t count, loff_t *ppos)
{
	struct rtl9603d_pon *p = file->private_data;
	char buf[32];
	unsigned int tag2 = 0;
	int sid = -1, n;

	(void)ppos;
	if (count >= sizeof(buf))
		return -EINVAL;
	if (copy_from_user(buf, ubuf, count))
		return -EFAULT;
	buf[count] = '\0';

	n = sscanf(buf, "%x %d", &tag2, &sid);
	if (n < 1 || tag2 > 0xffffU)
		return -EINVAL;
	if (n >= 2 && (sid < -1 || sid > 127))
		return -EINVAL;

	mutex_lock(&p->lock);
	p->oam_tx_tag2 = (u16)tag2;
	if (n >= 2)
		p->oam_tx_sid_override = sid;
	mutex_unlock(&p->lock);
	dev_info(p->dev, "OAM TX cfg updated: tag2=0x%04x sid=%d\n",
		 p->oam_tx_tag2, p->oam_tx_sid_override);
	return (ssize_t)count;
}

static const struct file_operations rtl9603d_oam_tx_cfg_fops = {
	.owner = THIS_MODULE,
	.open = simple_open,
	.read = rtl9603d_oam_tx_cfg_read,
	.write = rtl9603d_oam_tx_cfg_write,
	.llseek = default_llseek,
};

static void rtl9603d_pbo_rmw(struct rtl9603d_pon *p, u32 off, u32 mask, u32 val)
{
	u32 v = readl(p->pbo + off);

	writel((v & ~mask) | (val & mask), p->pbo + off);
}

static int rtl9603d_parse_u32_hex4(char *s, u32 out[4])
{
	char *tok;
	int i = 0;

	while ((tok = strsep(&s, " \t")) != NULL) {
		if (!*tok)
			continue;
		if (i >= 4 || kstrtou32(tok, 16, &out[i]))
			return -EINVAL;
		i++;
	}
	return i == 4 ? 0 : -EINVAL;
}

static ssize_t rtl9603d_cnt_mask3_write(struct file *file,
					const char __user *ubuf,
					size_t count, loff_t *ppos)
{
	struct rtl9603d_pon *p = file->private_data;
	char buf[64];
	u32 m[4];
	int err;

	(void)ppos;
	if (!count || count >= sizeof(buf))
		return -EINVAL;
	if (copy_from_user(buf, ubuf, count))
		return -EFAULT;
	buf[count] = '\0';

	err = rtl9603d_parse_u32_hex4(strim(buf), m);
	if (err)
		return err;

	mutex_lock(&p->lock);
	if (!p->pbo_ready || !p->pbo) {
		mutex_unlock(&p->lock);
		return -ENODEV;
	}
	writel(m[0], p->pbo + RTL9603D_PBO_US_CNT_MASK(3) + 0);
	writel(m[1], p->pbo + RTL9603D_PBO_US_CNT_MASK(3) + 4);
	writel(m[2], p->pbo + RTL9603D_PBO_US_CNT_MASK(3) + 8);
	writel(m[3], p->pbo + RTL9603D_PBO_US_CNT_MASK(3) + 12);
	mutex_unlock(&p->lock);
	dev_info(p->dev, "cnt_mask3 updated: 0x%08x 0x%08x 0x%08x 0x%08x\n",
		 m[0], m[1], m[2], m[3]);
	return (ssize_t)count;
}

static const struct file_operations rtl9603d_cnt_mask3_fops = {
	.owner = THIS_MODULE,
	.open = simple_open,
	.write = rtl9603d_cnt_mask3_write,
	.llseek = default_llseek,
};

static int rtl9603d_pbo_diag_aer(struct rtl9603d_pon *p, bool enable)
{
	if (!p->pbo_ready || !p->pbo)
		return -ENODEV;
	rtl9603d_pbo_rmw(p, RTL9603D_PBO_US_RX_CFG, RTL9603D_PBO_RX_AER,
			 enable ? RTL9603D_PBO_RX_AER : 0);
	dev_info(p->dev, "pbo_diag aer=%u rx_cfg_us=0x%08x\n",
		 enable, readl(p->pbo + RTL9603D_PBO_US_RX_CFG));
	return 0;
}

static int rtl9603d_pbo_diag_sdk(struct rtl9603d_pon *p)
{
	int err;

	if (!p->pbo_ready || !p->pbo)
		return -ENODEV;
	err = rtl9603d_pbo_sdk_reset(p, false);
	if (err)
		return err;
	rtl9603d_pbo_wedge_reset(&p->pbo_wedge);
	dev_info(p->dev, "pbo_diag sdk applied (laser stays %u)\n", p->laser_on);
	return 0;
}

static int rtl9603d_parse_vlan_args(char *args, unsigned int v[2])
{
	char *tok;
	int i = 0;

	while ((tok = strsep(&args, " \t")) != NULL) {
		if (!*tok)
			continue;
		if (i >= 2 || kstrtouint(tok, 10, &v[i]))
			return -EINVAL;
		i++;
	}
	if (i != 2 || v[0] > 3U || v[1] > 1U)
		return -EINVAL;
	return 0;
}

static int rtl9603d_pbo_diag_vlan(struct rtl9603d_pon *p, char *args)
{
	unsigned int v[2];
	int err;

	err = rtl9603d_parse_vlan_args(args, v);
	if (err)
		return err;

	err = regmap_update_bits(p->switch_regmap,
				 RTL9603D_SW_VLAN_EGR_TAG(RTL9603D_PORT_PON),
				 RTL9603D_SW_VLAN_EGR_TAG_MASK, v[0]);
	if (err)
		return err;
	err = regmap_update_bits(p->switch_regmap, RTL9603D_SW_VLAN_CTRL,
				 RTL9603D_SW_VLAN_CTRL_FILTER,
				 v[1] ? RTL9603D_SW_VLAN_CTRL_FILTER : 0);
	if (err)
		return err;
	dev_info(p->dev, "pbo_diag vlan egr5=%u vfilt=%u\n", v[0], v[1]);
	return 0;
}

static int rtl9603d_pbo_diag_sid64(struct rtl9603d_pon *p)
{
	unsigned int sid;

	if (!p->pbo_ready || !p->pbo)
		return -ENODEV;

	/* Mirror EPON SIDs 0..9 to 64..73 (dal_rtl9607c_ponmac.c:571-579,7963-7971). */
	for (sid = 0; sid < 10U; sid++) {
		u32 sq = readl(p->pbo + RTL9603D_PBO_US_SID2QID + 4U * (sid / 4U));
		u32 sv = readl(p->pbo + RTL9603D_PBO_US_SIDVALID + 4U * (sid / 32U));
		unsigned int qid = (sq >> ((sid % 4U) * 7U)) & 0x7fU;
		bool valid = !!(sv & BIT(sid % 32U));

		rtl9603d_pbo_sid2qid_set(p, sid + 64U, qid);
		rtl9603d_pbo_sidvalid_set(p, sid + 64U, valid);
	}
	dev_info(p->dev, "pbo_diag sid64 mirrored 0..9->64..73: sv0=0x%08x sv2=0x%08x\n",
		 readl(p->pbo + RTL9603D_PBO_US_SIDVALID),
		 readl(p->pbo + RTL9603D_PBO_US_SIDVALID + 8));
	return 0;
}

static int rtl9603d_pbo_diag_io0_sdk(struct rtl9603d_pon *p)
{
	if (!p->pbo_ready || !p->pbo)
		return -ENODEV;
	writel(RTL9603D_PBO_IO_CMD_0_US_SDK_VAL, p->pbo + RTL9603D_PBO_US_DMA_CTRL);
	dev_info(p->dev, "pbo_diag io0_sdk io0=0x%08x\n",
		 readl(p->pbo + RTL9603D_PBO_US_DMA_CTRL));
	return 0;
}

static int rtl9603d_pbo_diag_probe6(struct rtl9603d_pon *p)
{
	if (!p->pbo_ready || !p->pbo)
		return -ENODEV;
	rtl9603d_pbo_rmw(p, RTL9603D_PBO_US_PROBE_SEL,
			 RTL9603D_PBO_PROBE_DBG_FUNC_B6,
			 RTL9603D_PBO_PROBE_DBG_FUNC_B6);
	rtl9603d_pbo_rmw(p, RTL9603D_PBO_DS_PROBE_SEL,
			 RTL9603D_PBO_PROBE_DBG_FUNC_B6,
			 RTL9603D_PBO_PROBE_DBG_FUNC_B6);
	dev_info(p->dev, "pbo_diag probe6 us=0x%08x ds=0x%08x\n",
		 readl(p->pbo + RTL9603D_PBO_US_PROBE_SEL),
		 readl(p->pbo + RTL9603D_PBO_DS_PROBE_SEL));
	return 0;
}

static int rtl9603d_pbo_diag_dispatch(struct rtl9603d_pon *p, char *s)
{
	if (!strcmp(s, "aer1"))
		return rtl9603d_pbo_diag_aer(p, true);
	if (!strcmp(s, "aer0"))
		return rtl9603d_pbo_diag_aer(p, false);
	if (!strcmp(s, "sdk"))
		return rtl9603d_pbo_diag_sdk(p);
	if (!strcmp(s, "sid64"))
		return rtl9603d_pbo_diag_sid64(p);
	if (!strcmp(s, "io0_sdk"))
		return rtl9603d_pbo_diag_io0_sdk(p);
	if (!strcmp(s, "probe6"))
		return rtl9603d_pbo_diag_probe6(p);
	if (!strncmp(s, "vlan ", 5))
		return rtl9603d_pbo_diag_vlan(p, s + 5);
	return -EINVAL;
}

static ssize_t rtl9603d_pbo_diag_write(struct file *file,
				       const char __user *ubuf,
				       size_t count, loff_t *ppos)
{
	struct rtl9603d_pon *p = file->private_data;
	char buf[32], *s;
	int err;

	(void)ppos;
	if (!count || count >= sizeof(buf))
		return -EINVAL;
	if (copy_from_user(buf, ubuf, count))
		return -EFAULT;
	buf[count] = '\0';
	s = strim(buf);

	mutex_lock(&p->lock);
	err = rtl9603d_pbo_diag_dispatch(p, s);
	mutex_unlock(&p->lock);
	return err ? err : (ssize_t)count;
}

static const struct file_operations rtl9603d_pbo_diag_fops = {
	.owner = THIS_MODULE,
	.open = simple_open,
	.write = rtl9603d_pbo_diag_write,
	.llseek = default_llseek,
};

static int rtl9603d_pon_status_show(struct seq_file *s, void *unused)
{
	struct rtl9603d_pon *p = s->private;
	u32 soc_state = 0, block_en = 0, pon_ctrl = 0, epon_ctrl = 0;

	(void)unused;
	if (p->sysctl) {
		soc_state = readl(p->sysctl + RTL9603D_SYSCTL_SOC_STATE);
		block_en = readl(p->sysctl + RTL9603D_SYSCTL_BLOCK_EN);
	}
	regmap_read(p->switch_regmap, RTL9603D_SERDES_PON_CTRL, &pon_ctrl);
	regmap_read(p->switch_regmap, RTL9603D_EPON_CTRL, &epon_ctrl);

	seq_printf(s, "mode:              %s\n", p->epon_mode ? "epon" : "gpon");
	seq_printf(s, "sysctl_soc_state:  0x%08x (ready=%u)\n",
		   soc_state, !!(soc_state & RTL9603D_SYSCTL_SOC_STATE_READY));
	seq_printf(s, "sysctl_block_en:   0x%08x (pktbuf=%u)\n",
		   block_en, !!(block_en & RTL9603D_SYSCTL_BLOCK_EN_PKTBUF));
	seq_printf(s, "serdes_pon_ctrl:   0x%08x (mode=0x%02lx)\n",
		   pon_ctrl, (unsigned long)(pon_ctrl & RTL9603D_SERDES_PON_CTRL_MODE));

	seq_printf(s, "wsds_ana_00:       0x%08x (tx_dis_optic=%u)\n",
		   readl(p->serdes + RTL9603D_WSDS_ANA_00),
		   !!(readl(p->serdes + RTL9603D_WSDS_ANA_00) &
		      RTL9603D_WSDS_ANA_00_TX_DIS_OPTIC));
	seq_printf(s, "wsds_dig_00:       0x%08x\n",
		   readl(p->serdes + RTL9603D_WSDS_DIG_00));
	seq_printf(s, "wsds_dig_02:       0x%08x\n",
		   readl(p->serdes + RTL9603D_WSDS_DIG_02));
	seq_printf(s, "wsds_dig_18:       0x%08x (burst_oe=%u tx_dis_oe=%u)\n",
		   readl(p->serdes + RTL9603D_WSDS_DIG_18),
		   !!(readl(p->serdes + RTL9603D_WSDS_DIG_18) &
		      RTL9603D_WSDS_DIG_18_BURST_OE),
		   !!(readl(p->serdes + RTL9603D_WSDS_DIG_18) &
		      RTL9603D_WSDS_DIG_18_TX_DIS_OPTIC_OE));
	seq_printf(s, "wsds_force_ben:    0x%08x\n",
		   readl(p->serdes + RTL9603D_WSDS_FORCE_BEN));
	seq_printf(s, "sds_wdig_reg16:    0x%08x\n",
		   readl(p->serdes + RTL9603D_SDS_WDIG_REG16));
	seq_printf(s, "sds_ext_reg29:     0x%08x (sync=%u signal=%u)\n",
		   readl(p->serdes + RTL9603D_SDS_EXT_REG29),
		   !!(readl(p->serdes + RTL9603D_SDS_EXT_REG29) &
		      RTL9603D_SDS_EXT_REG29_SYNC),
		   !!(readl(p->serdes + RTL9603D_SDS_EXT_REG29) &
		      RTL9603D_SDS_EXT_REG29_SIGNAL));

	seq_printf(s, "gpon_awake:        %u\n", p->gpon_awake);
	if (!p->epon_mode) {
		seq_printf(s, "gpon_pre:          onu_ctrl=0x%08x ds_los=0x%08x\n",
			   p->pre_onu_ctrl, p->pre_ds_los);
		seq_printf(s, "gpon_reset_ctrl:   0x%08x\n",
			   readl(p->gpon + RTL9603D_GPON_RESET_CTRL));
		seq_printf(s, "gpon_revision:     0x%08x\n",
			   readl(p->gpon + RTL9603D_GPON_REVISION));
		seq_printf(s, "gpon_selftest:     0x%08x\n",
			   readl(p->gpon + RTL9603D_GPON_MEM_SELFTEST));
		seq_printf(s, "gpon_onu_ctrl:     0x%08x\n",
			   readl(p->gpon + RTL9603D_ONU_CTRL));
		seq_printf(s, "gpon_ds_los:       0x%08x\n",
			   readl(p->gpon + RTL9603D_GTC_DS_LOS));
		seq_printf(s, "gpon_superframe:   0x%08x\n",
			   readl(p->gpon + RTL9603D_GTC_DS_SUPERFRAME));
		seq_printf(s, "gpon_us_ctrl:      0x%08x\n",
			   readl(p->gpon + RTL9603D_GTC_US_CTRL));
	}
	seq_printf(s, "epon_ctrl_0x00:    0x%08x\n", epon_ctrl);
	seq_printf(s, "pbo_reserved_mem:  us=%pa ds=%pa\n",
		   &p->pbo_us_phys, &p->pbo_ds_phys);

	if (p->pktbuf_on && p->pbo) {
		seq_printf(s, "pbo_us_stat:       0x%08x (init_done=%u)\n",
			   readl(p->pbo + RTL9603D_PBO_US_STAT),
			   !!(readl(p->pbo + RTL9603D_PBO_US_STAT) &
			      RTL9603D_PBO_STAT_INIT_DONE));
		seq_printf(s, "pbo_ds_stat:       0x%08x (init_done=%u)\n",
			   readl(p->pbo + RTL9603D_PBO_DS_STAT),
			   !!(readl(p->pbo + RTL9603D_PBO_DS_STAT) &
			      RTL9603D_PBO_STAT_INIT_DONE));
	} else {
		seq_puts(s, "pbo:               gated off (skipped safely)\n");
	}
	rtl9603d_seq_gpio_regs(s, p);
	rtl9603d_seq_ben_cfg(s, p);

	return 0;
}
DEFINE_SHOW_ATTRIBUTE(rtl9603d_pon_status);

static void rtl9603d_probe_hw_init(struct rtl9603d_pon *p, bool want_epon)
{
	int err;

	mutex_lock(&p->lock);
	if (epon_auto_init) {
		p->pre_onu_ctrl = readl(p->gpon + RTL9603D_ONU_CTRL);
		p->pre_ds_los = readl(p->gpon + RTL9603D_GTC_DS_LOS);
		err = rtl9603d_apply_mode(p, want_epon, false);
		if (!err)
			err = rtl9603d_pbo_enable_clk_and_init(p);
		if (err)
			rtl9603d_tx_safety_cutoff(p, "init_error");
	} else {
		sds_keep_laser_off(p);
		dev_info(p->dev, "RTL9607C PON safe bench probe: SerDes/MAC/PBO init deferred (epon_auto_init=0, laser OFF)\n");
	}
	mutex_unlock(&p->lock);
}

static int rtl9603d_pon_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct device_node *np = dev->of_node;
	struct rtl9603d_pon *p;
	struct resource res;
	bool want_epon = strcmp(pon_mode, "gpon") != 0;
	u32 block_en;
	int err;

	p = devm_kzalloc(dev, sizeof(*p), GFP_KERNEL);
	if (!p)
		return -ENOMEM;
	p->dev = dev;
	p->last_los = -1;
	p->ddm_hwmon_idx = -1;
	p->tx_trip_reason = "none";
	mutex_init(&p->lock);
	spin_lock_init(&p->rx_lock);
	spin_lock_init(&p->oam_log_lock);
	p->oam_tx_tag2 = RTL9603D_CPUTAG_W2_OAM_DEFAULT;
	p->oam_tx_sid_override = -1;
	init_waitqueue_head(&p->rx_wq);
	INIT_DELAYED_WORK(&p->epon_work, rtl9603d_epon_work_fn);
	INIT_DELAYED_WORK(&p->tx_power_work, rtl9603d_tx_power_fn);
	INIT_DELAYED_WORK(&p->tx_safety_work, rtl9603d_tx_safety_work_fn);

	p->switch_regmap = syscon_regmap_lookup_by_phandle(np, "realtek,switch");
	if (IS_ERR(p->switch_regmap))
		return dev_err_probe(dev, PTR_ERR(p->switch_regmap),
				     "failed to get switch syscon\n");

	p->serdes = devm_platform_ioremap_resource_byname(pdev, "serdes");
	if (IS_ERR(p->serdes))
		return PTR_ERR(p->serdes);

	p->gpon = devm_platform_ioremap_resource_byname(pdev, "gpon");
	if (IS_ERR(p->gpon))
		return PTR_ERR(p->gpon);

	p->pbo = devm_platform_ioremap_resource_byname(pdev, "pbo");
	if (IS_ERR(p->pbo))
		return PTR_ERR(p->pbo);

	p->sysctl = devm_ioremap(dev, 0x18000000, 0x700);
	if (!p->sysctl)
		return -ENOMEM;

	p->gpio0 = devm_ioremap(dev, RTL9603D_GPIO0_PHYS, RTL9603D_GPIO0_SIZE);
	if (!p->gpio0)
		dev_warn(dev, "failed to map gpio0 regs for diagnostics\n");

	/* Request TX_DISABLE asserted (HIGH = laser OFF) before touching PON. */
	p->tx_disable_gpio = devm_gpiod_get_optional(dev, "tx-disable",
						     GPIOD_OUT_HIGH);
	if (IS_ERR(p->tx_disable_gpio))
		return dev_err_probe(dev, PTR_ERR(p->tx_disable_gpio),
				     "failed to get tx-disable gpio\n");

	/* Optional active-low TX power rail (logical 0 = physical HIGH = OFF). */
	p->tx_power_gpio = devm_gpiod_get_optional(dev, "tx-power",
						   GPIOD_OUT_LOW);
	if (IS_ERR(p->tx_power_gpio))
		return dev_err_probe(dev, PTR_ERR(p->tx_power_gpio),
				     "failed to get tx-power gpio\n");

	if (!of_reserved_mem_region_to_resource_byname(np, "pbo-us", &res))
		p->pbo_us_phys = res.start;
	if (!of_reserved_mem_region_to_resource_byname(np, "pbo-ds", &res))
		p->pbo_ds_phys = res.start;

	/* Guarantee optical transmitter remains strictly disabled at boot. */
	sds_keep_laser_off(p);

	block_en = readl(p->sysctl + RTL9603D_SYSCTL_BLOCK_EN);
	p->pktbuf_on = (block_en & RTL9603D_SYSCTL_BLOCK_EN_PKTBUF) == RTL9603D_SYSCTL_BLOCK_EN_PKTBUF;
	p->epon_mode = want_epon;

	rtl9603d_probe_hw_init(p, want_epon);

	p->omci = pon_omci_port_create(dev, &rtl9603d_omci_ops, p);
	if (IS_ERR(p->omci)) {
		dev_warn(dev, "pon_omci_port_create failed: %pe\n", p->omci);
		p->omci = NULL;
	}

	p->pondev = pon_device_register(dev, &rtl9603d_pon_ops, 64, 8, 8, p);
	if (IS_ERR(p->pondev)) {
		dev_warn(dev, "pon_device_register failed: %pe\n", p->pondev);
		p->pondev = NULL;
	}

	p->miscdev.minor = MISC_DYNAMIC_MINOR;
	p->miscdev.name = RTL9603D_EPON_DEV_NAME;
	p->miscdev.fops = &rtl9603d_epon_dev_fops;
	p->miscdev.parent = dev;
	err = misc_register(&p->miscdev);
	if (err)
		dev_warn(dev, "misc_register(%s) failed: %d\n",
			 RTL9603D_EPON_DEV_NAME, err);
	else
		p->misc_registered = true;

	err = rtl960x_pon_rx_register(rtl9603d_epon_rx_cb, p);
	if (err)
		dev_warn(dev, "rtl960x_pon_rx_register failed: %d\n", err);

	if (p->epon_mode && epon_auto_init)
		schedule_delayed_work(&p->epon_work,
				      msecs_to_jiffies(EPON_WATCH_FAST_MS));

	dev_info(dev,
		 "rtl9603d-pon: mode=%s awake=%u pbo=%u omci=%u pondev=%u epondev=%u (laser OFF)\n",
		 p->epon_mode ? "epon" : "gpon",
		 p->gpon_awake, p->pbo_ready, !!p->omci, !!p->pondev,
		 p->misc_registered);

	if (IS_ENABLED(CONFIG_DEBUG_FS)) {
		p->dbg_dir = debugfs_create_dir("rtl9603d-pon", NULL);
		if (!IS_ERR_OR_NULL(p->dbg_dir)) {
			debugfs_create_file("status", 0444, p->dbg_dir, p,
					    &rtl9603d_pon_status_fops);
			debugfs_create_file("epon", 0444, p->dbg_dir, p,
					    &rtl9603d_pon_epon_fops);
			debugfs_create_file("epon_status", 0444, p->dbg_dir, p,
					    &rtl9603d_epon_status_fops);
			debugfs_create_file("mode", 0600, p->dbg_dir, p,
					    &rtl9603d_mode_fops);
			debugfs_create_file("epon_mac", 0600, p->dbg_dir, p,
					    &rtl9603d_epon_mac_fops);
			debugfs_create_file("laser", 0600, p->dbg_dir, p,
					    &rtl9603d_laser_fops);
			debugfs_create_file("epon_cdr_reset", 0200, p->dbg_dir, p,
					    &rtl9603d_cdr_reset_fops);
			debugfs_create_file("epon_init", 0200, p->dbg_dir, p,
					    &rtl9603d_epon_init_fops);
			debugfs_create_file("pbo_init", 0200, p->dbg_dir, p,
					    &rtl9603d_pbo_init_fops);
			debugfs_create_file("tx_dis", 0200, p->dbg_dir, p,
					    &rtl9603d_txdis_fops);
			debugfs_create_file("serdes", 0444, p->dbg_dir, p,
					    &rtl9603d_serdes_fops);
			debugfs_create_file("epon_reg_req", 0200, p->dbg_dir, p,
					    &rtl9603d_reg_req_fops);
			debugfs_create_file("oam_dump", 0444, p->dbg_dir, p,
					    &rtl9603d_oam_dump_fops);
			debugfs_create_file("oam_tx_cfg", 0600, p->dbg_dir, p,
					    &rtl9603d_oam_tx_cfg_fops);
			debugfs_create_file("cnt_mask3", 0200, p->dbg_dir, p,
					    &rtl9603d_cnt_mask3_fops);
			debugfs_create_file("pbo_diag", 0200, p->dbg_dir, p,
					    &rtl9603d_pbo_diag_fops);
		}
	}

	platform_set_drvdata(pdev, p);
	return 0;
}

static void rtl9603d_pon_remove(struct platform_device *pdev)
{
	struct rtl9603d_pon *p = platform_get_drvdata(pdev);

	mutex_lock(&p->lock);
	p->removing = true;
	mutex_unlock(&p->lock);

	rtl960x_pon_rx_unregister(rtl9603d_epon_rx_cb);
	cancel_delayed_work_sync(&p->epon_work);
	cancel_delayed_work_sync(&p->tx_power_work);
	cancel_delayed_work_sync(&p->tx_safety_work);

	if (p->misc_registered)
		misc_deregister(&p->miscdev);
	debugfs_remove_recursive(p->dbg_dir);
	if (p->pondev)
		pon_device_unregister(p->pondev);
	if (p->omci)
		pon_omci_port_remove(p->omci);

	mutex_lock(&p->lock);
	rtl9603d_epon_los_drop_all(p);
	sds_keep_laser_off(p);
	mutex_unlock(&p->lock);
}

static const struct of_device_id rtl9603d_pon_of_match[] = {
	{ .compatible = "realtek,rtl9607c-pon" },
	{ .compatible = "realtek,rtl9603d-pon" },
	{}
};
MODULE_DEVICE_TABLE(of, rtl9603d_pon_of_match);

static struct platform_driver rtl9603d_pon_driver = {
	.probe	= rtl9603d_pon_probe,
	.remove	= rtl9603d_pon_remove,
	.driver	= {
		.name		= "rtl9603d-pon",
		.of_match_table	= rtl9603d_pon_of_match,
	},
};
module_platform_driver(rtl9603d_pon_driver);

MODULE_DESCRIPTION("Realtek RTL9603CVD/RTL9601D-VD PON & EPON driver");
MODULE_LICENSE("GPL");
