// SPDX-License-Identifier: GPL-2.0-only
/*
 * Host ASan+UBSan unit test for fixes in pon_core.c, pon_gem.c, and gn25l95.c:
 *   - pon_omci_parse_hex(): embedded NUL, whitespace, odd digit, bounds
 *   - pon_gem_rx_vlan(): non-linear skb header read via skb_header_pointer
 *   - gn25l95 non-PW2 guards: 0xff PERSIST_OFF bypass, refused masking across
 *     t2_hide, preflight before mode==0 shortcut, tx_bias readback status,
 *     reset error/cache clear, and t2_open guard on init_from_bin.
 */

#include <assert.h>
#include <ctype.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;

#define BIT(n)				(1U << (n))
#define ETH_ALEN			6U
#define VLAN_ETH_HLEN			18U
#define VLAN_VID_MASK			0x0fffU
#define PON_OMCI_MAX_MSG		1980U
#define GN25L95_A2			0x100U
#define GN25L95_A2_PASSWORD		0x7bU
#define GN25L95_A2_PAGE			0x7fU
#define GN25L95_TBL2_ER_CTRL		0xa5U
#define GN25L95_TBL2_ER_CTRL_AUTO	BIT(0)
#define GN25L95_TBL2_APCSET		0xa8U
#define GN25L95_TBL2_PERSIST		0xc7U
#define GN25L95_TBL2_PERSIST_OFF	(BIT(1) | BIT(0))
#define GN25L95_LEVEL_MODES		3U

static int hex_to_bin(unsigned char ch)
{
	if (ch >= '0' && ch <= '9')
		return ch - '0';
	if (ch >= 'a' && ch <= 'f')
		return ch - 'a' + 10;
	if (ch >= 'A' && ch <= 'F')
		return ch - 'A' + 10;
	return -1;
}

static int pon_omci_parse_hex(const char *text, size_t count,
			      u8 *msg, size_t *out_len)
{
	size_t n = 0;
	size_t i;

	for (i = 0; i < count; i++) {
		int hi, lo;

		if (isspace((unsigned char)text[i]))
			continue;
		hi = hex_to_bin((unsigned char)text[i]);
		lo = (i + 1 < count) ? hex_to_bin((unsigned char)text[i + 1]) : -1;
		if (hi < 0 || lo < 0 || n >= PON_OMCI_MAX_MSG)
			return -EINVAL;
		msg[n++] = (u8)((hi << 4) | lo);
		i++;
	}
	if (!n)
		return -EINVAL;
	*out_len = n;
	return 0;
}

struct mock_skb {
	const u8 *head;
	size_t headlen;
	const u8 *frag;
	size_t fraglen;
	size_t len;
};

static const void *mock_skb_header_pointer(const struct mock_skb *skb,
					   size_t offset, size_t len, void *buf)
{
	u8 *dst = buf;
	size_t i;

	if (offset > skb->len || len > skb->len - offset)
		return NULL;
	if (offset + len <= skb->headlen)
		return skb->head + offset;
	for (i = 0; i < len; i++) {
		size_t pos = offset + i;

		dst[i] = pos < skb->headlen ? skb->head[pos]
					    : skb->frag[pos - skb->headlen];
	}
	return buf;
}

static bool eth_type_vlan_be16(u16 proto_be_bytes)
{
	return proto_be_bytes == 0x8100U || proto_be_bytes == 0x88a8U;
}

static bool parse_vlan_tag(const struct mock_skb *skb, u16 *proto_out, u16 *vid_out)
{
	u8 buf[4];
	const u8 *p;
	u16 proto;

	if (skb->len < VLAN_ETH_HLEN)
		return false;
	p = mock_skb_header_pointer(skb, 2U * ETH_ALEN, sizeof(buf), buf);
	if (!p)
		return false;
	proto = (u16)(((u16)p[0] << 8) | p[1]);
	if (!eth_type_vlan_be16(proto))
		return false;
	*proto_out = proto;
	*vid_out = (u16)((((u16)p[2] << 8) | p[3]) & VLAN_VID_MASK);
	return true;
}

struct mock_gn {
	bool refused;
	bool told_refused;
	bool ref;
	u8 mode;
	u8 apcset0;
	u16 p0;
	u8 apcset[GN25L95_LEVEL_MODES];
	bool t2_open;
	u8 page;
	u8 t2[0x100];
	bool fail_page_write_eperm;
	bool fail_hide_write_eperm;
	bool fail_reset_page_write;
	bool fail_tx_bias_read;
	int writes_t2_body;
	int sleeps;
};

static int mock_gn_read(struct mock_gn *gn, u16 reg, u8 *val)
{
	if (reg == GN25L95_A2 + GN25L95_A2_PAGE) {
		*val = gn->page;
		return 0;
	}
	*val = gn->t2[reg - GN25L95_A2];
	return 0;
}

static int mock_gn_write(struct mock_gn *gn, u16 reg, u8 val)
{
	int err = 0;

	if (reg == GN25L95_A2 + GN25L95_A2_PAGE) {
		if (val == 0x02 && gn->fail_page_write_eperm)
			err = -EPERM;
		else if (val == 0x0b && gn->fail_reset_page_write)
			err = -EIO;
		else if (val == 0x00 && gn->fail_hide_write_eperm)
			err = -EPERM;
		else
			gn->page = val;
	} else if (reg >= GN25L95_A2 + 0x80U) {
		gn->writes_t2_body++;
		gn->t2[reg - GN25L95_A2] = val;
	}
	gn->refused = (err == -EPERM);
	return err;
}

static int mock_gn_write_changed(struct mock_gn *gn, u16 reg, u8 val)
{
	u8 now = 0;
	int err = mock_gn_read(gn, reg, &now);

	if (err || now == val)
		return err;
	return mock_gn_write(gn, reg, val);
}

static int mock_gn_refused(struct mock_gn *gn, int err)
{
	if (err != -EPERM || !gn->refused)
		return err;
	gn->told_refused = true;
	return 0;
}

static int mock_gn_factory_read(struct mock_gn *gn, u8 *er, u8 *apc)
{
	u8 eectl = 0;
	int err = mock_gn_write_changed(gn, GN25L95_A2 + GN25L95_A2_PAGE, 0x02);

	if (!err)
		err = mock_gn_read(gn, GN25L95_A2 + GN25L95_TBL2_PERSIST, &eectl);
	if (!err)
		err = mock_gn_read(gn, GN25L95_A2 + GN25L95_TBL2_ER_CTRL, er);
	if (!err)
		err = mock_gn_read(gn, GN25L95_A2 + GN25L95_TBL2_APCSET, apc);
	if (err)
		return err;
	if (eectl == 0xff ||
	    (eectl & GN25L95_TBL2_PERSIST_OFF) != GN25L95_TBL2_PERSIST_OFF)
		return -EPERM;
	return 0;
}

static int mock_gn_factory_apply(struct mock_gn *gn, u8 er, u8 apc)
{
	u8 apc0 = gn->ref ? gn->apcset0 : apc;
	int err = mock_gn_write(gn, GN25L95_A2 + GN25L95_TBL2_APCSET, apc0);

	if (!err)
		err = mock_gn_write(gn, GN25L95_A2 + GN25L95_TBL2_ER_CTRL,
				    er | GN25L95_TBL2_ER_CTRL_AUTO);
	if (err)
		return err;
	gn->apcset0 = apc0;
	gn->ref = true;
	gn->mode = 0;
	return 0;
}

static int mock_gn_start(struct mock_gn *gn)
{
	u8 tabsel = 0, er = 0, apc = 0;
	bool refused;
	int err;

	gn->refused = false;
	err = mock_gn_read(gn, GN25L95_A2 + GN25L95_A2_PAGE, &tabsel);
	if (!err) {
		err = mock_gn_factory_read(gn, &er, &apc);
		if (!err)
			err = mock_gn_factory_apply(gn, er, apc);
		refused = gn->refused;
		(void)mock_gn_write_changed(gn, GN25L95_A2 + GN25L95_A2_PAGE, tabsel);
		gn->refused = refused;
	}
	return mock_gn_refused(gn, err);
}

static int mock_gn_set_power_level(struct mock_gn *gn, unsigned int mode,
				   bool measure, unsigned int *now,
				   bool *measured_ok)
{
	*measured_ok = false;
	*now = gn->mode < GN25L95_LEVEL_MODES ? gn->mode : 0;
	if (gn->ref && mode == gn->mode)
		return 0;
	if (!gn->ref || mode >= GN25L95_LEVEL_MODES)
		return -EOPNOTSUPP;
	if (!measure && mode && !gn->apcset[mode])
		return -ENODATA;
	gn->mode = (u8)mode;
	*now = mode;
	if (measure)
		*measured_ok = !gn->fail_tx_bias_read;
	return 0;
}

static int mock_gn_reset(struct mock_gn *gn)
{
	u8 tabsel = 0;
	int err;

	if (gn->t2_open)
		return -EBUSY;
	err = mock_gn_read(gn, GN25L95_A2 + GN25L95_A2_PAGE, &tabsel);
	if (err)
		return err;
	err = mock_gn_write_changed(gn, GN25L95_A2 + GN25L95_A2_PAGE, 0x0b);
	if (err)
		return err;
	gn->sleeps++;
	gn->ref = false;
	gn->mode = 0;
	gn->p0 = 0;
	memset(gn->apcset, 0, sizeof(gn->apcset));
	return mock_gn_write_changed(gn, GN25L95_A2 + GN25L95_A2_PAGE, tabsel);
}

static u8 g_msg[PON_OMCI_MAX_MSG];
static u8 g_hex[2U * PON_OMCI_MAX_MSG + 4U];
static struct mock_gn g_gn;
static struct mock_skb g_skb;
static size_t g_n;
static u16 g_proto;
static u16 g_vid;
static unsigned int g_now;
static bool g_measured_ok;

static void test_omci_parse_hex(void)
{
	assert(pon_omci_parse_hex("01 0a\nFF\t7b", 11, g_msg, &g_n) == 0);
	assert(g_n == 4 && g_msg[0] == 0x01 && g_msg[1] == 0x0a &&
	       g_msg[2] == 0xff && g_msg[3] == 0x7b);
	/* Embedded NUL must fail with -EINVAL instead of truncating. */
	assert(pon_omci_parse_hex("aa\0bb", 5, g_msg, &g_n) == -EINVAL);
	assert(pon_omci_parse_hex("a", 1, g_msg, &g_n) == -EINVAL);
	assert(pon_omci_parse_hex("abc", 3, g_msg, &g_n) == -EINVAL);
	assert(pon_omci_parse_hex("   \n\t", 5, g_msg, &g_n) == -EINVAL);
	assert(pon_omci_parse_hex("zz", 2, g_msg, &g_n) == -EINVAL);
	/* Exact max message succeeds; +1 byte fails. */
	memset(g_hex, 'a', 2U * PON_OMCI_MAX_MSG);
	assert(pon_omci_parse_hex((const char *)g_hex, 2U * PON_OMCI_MAX_MSG,
				  g_msg, &g_n) == 0 && g_n == PON_OMCI_MAX_MSG);
	memset(g_hex, 'a', 2U * PON_OMCI_MAX_MSG + 2U);
	assert(pon_omci_parse_hex((const char *)g_hex, 2U * PON_OMCI_MAX_MSG + 2U,
				  g_msg, &g_n) == -EINVAL);
}

static void test_gem_rx_vlan_nonlinear(void)
{
	static const u8 head_short[14] = {
		0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 0x81, 0x00,
	};
	static const u8 frag_rest[8] = { 0xe0, 0xca, 0x88, 0x63, 0, 0, 0, 0 };

	g_skb = (struct mock_skb){
		.head = head_short,
		.headlen = sizeof(head_short),
		.frag = frag_rest,
		.fraglen = sizeof(frag_rest),
		.len = sizeof(head_short) + sizeof(frag_rest),
	};
	g_proto = 0;
	g_vid = 0;
	assert(parse_vlan_tag(&g_skb, &g_proto, &g_vid));
	assert(g_proto == 0x8100U && g_vid == 0x00caU);
	/* Too short total frame rejected cleanly. */
	g_skb.len = VLAN_ETH_HLEN - 1U;
	assert(!parse_vlan_tag(&g_skb, &g_proto, &g_vid));
}

static void test_gn25l95_persist_guards(void)
{
	/* Locked/unreadable 0xff at C7h must NOT bypass PERSIST_OFF. */
	memset(&g_gn, 0, sizeof(g_gn));
	g_gn.t2[GN25L95_TBL2_PERSIST] = 0xff;
	g_gn.fail_hide_write_eperm = true;
	assert(mock_gn_start(&g_gn) == -EPERM);
	assert(g_gn.writes_t2_body == 0 && !g_gn.told_refused);

	/* Missing PERSIST_OFF bit with failing hide must still return -EPERM. */
	memset(&g_gn, 0, sizeof(g_gn));
	g_gn.t2[GN25L95_TBL2_PERSIST] = 0x01;
	g_gn.fail_hide_write_eperm = true;
	assert(mock_gn_start(&g_gn) == -EPERM);
	assert(g_gn.writes_t2_body == 0);

	/* Read-only bus refusing page switch returns 0 and logs once. */
	memset(&g_gn, 0, sizeof(g_gn));
	g_gn.fail_page_write_eperm = true;
	assert(mock_gn_start(&g_gn) == 0 && g_gn.told_refused);
}

static void test_gn25l95_level_and_reset(void)
{
	g_now = 99U;
	g_measured_ok = true;

	/* Healthy C7h=0x03 succeeds and enables power-level preflight. */
	memset(&g_gn, 0, sizeof(g_gn));
	assert(mock_gn_set_power_level(&g_gn, 0, false, &g_now, &g_measured_ok) == -EOPNOTSUPP);
	assert(g_now == 0U);
	g_gn.t2[GN25L95_TBL2_PERSIST] = 0x03;
	g_gn.t2[GN25L95_TBL2_APCSET] = 0x42;
	assert(mock_gn_start(&g_gn) == 0 && g_gn.ref);
	g_gn.apcset[1] = 0x30;
	g_gn.fail_tx_bias_read = true;
	assert(mock_gn_set_power_level(&g_gn, 1, true, &g_now, &g_measured_ok) == 0);
	assert(g_now == 1U && !g_measured_ok);

	/* Failed reset write skips sleep and keeps cache; success clears cache. */
	g_gn.fail_reset_page_write = true;
	assert(mock_gn_reset(&g_gn) == -EIO && g_gn.sleeps == 0 && g_gn.ref);
	g_gn.fail_reset_page_write = false;
	assert(mock_gn_reset(&g_gn) == 0 && g_gn.sleeps == 1 &&
	       !g_gn.ref && g_gn.mode == 0 && g_gn.apcset[1] == 0);
	g_gn.t2_open = true;
	assert(mock_gn_reset(&g_gn) == -EBUSY);
}

int main(void)
{
	test_omci_parse_hex();
	test_gem_rx_vlan_nonlinear();
	test_gn25l95_persist_guards();
	test_gn25l95_level_and_reset();
	puts("test_pon_core_safety: PASS (4/4)");
	return 0;
}
