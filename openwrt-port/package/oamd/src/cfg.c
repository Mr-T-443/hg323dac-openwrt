/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Reads /etc/config/gr6011 via libuci on OpenWrt (USE_UCI=1), or directly
 * parses UCI option lines on host tests (USE_UCI=0).
 */
#include "cfg.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(USE_UCI) && USE_UCI
#include <uci.h>
#endif

int cfg_parse_hex(const char *s, uint8_t *out, int n)
{
	int got = 0, half = -1;

	if (!s || n <= 0)
		return -1;
	for (; *s; s++) {
		int v;

		if (*s >= '0' && *s <= '9')
			v = *s - '0';
		else if (*s >= 'a' && *s <= 'f')
			v = *s - 'a' + 10;
		else if (*s >= 'A' && *s <= 'F')
			v = *s - 'A' + 10;
		else if (half < 0 && (*s == ':' || *s == '-' || *s == ' '))
			continue;
		else
			return -1;
		if (half < 0) {
			half = v;
		} else {
			if (got >= n)
				return -1;
			out[got++] = (uint8_t)((half << 4) | v);
			half = -1;
		}
	}
	return (got == n && half < 0) ? 0 : -1;
}

int cfg_parse_mac(const char *s, uint8_t out[6])
{
	if (cfg_parse_hex(s, out, 6) != 0)
		return -1;
	/* Reject multicast/group and all-zero addresses */
	if ((out[0] & 1U) ||
	    !(out[0] | out[1] | out[2] | out[3] | out[4] | out[5]))
		return -1;
	return 0;
}

static void copy_str(char *dst, size_t max, const char *src)
{
	size_t n = strlen(src);

	if (n >= max)
		n = max - 1;
	memcpy(dst, src, n);
	dst[n] = '\0';
}

static void apply_kv(struct oamd_cfg *c, const char *k, const char *v)
{
	if (strcmp(k, "mode") == 0)
		copy_str(c->mode, sizeof(c->mode), v);
	else if (strcmp(k, "epon_mac") == 0) {
		uint8_t tmp[6];

		if (cfg_parse_mac(v, tmp) == 0)
			memcpy(c->mac, tmp, sizeof(tmp));
	} else if (strcmp(k, "laser") == 0)
		c->laser = (strcmp(v, "1") == 0);
	else if (strcmp(k, "oui") == 0) {
		uint8_t tmp[3];

		if (cfg_parse_hex(v, tmp, 3) == 0)
			memcpy(c->ctc_oui, tmp, sizeof(tmp));
	}
	else if (strcmp(k, "vendor_id") == 0)
		copy_str(c->vendor_id, sizeof(c->vendor_id), v);
	else if (strcmp(k, "model") == 0)
		copy_str(c->model, sizeof(c->model), v);
	else if (strcmp(k, "hw_ver") == 0)
		copy_str(c->hw_ver, sizeof(c->hw_ver), v);
	else if (strcmp(k, "ext_model") == 0)
		copy_str(c->ext_model, sizeof(c->ext_model), v);
	else if (strcmp(k, "loid") == 0)
		copy_str(c->loid, sizeof(c->loid), v);
	else if (strcmp(k, "loid_passwd") == 0)
		copy_str(c->loid_passwd, sizeof(c->loid_passwd), v);
	else if (strcmp(k, "silent_mode") == 0)
		c->silent_mode = (atoi(v) != 0);
	else if (strcmp(k, "accept_reboot") == 0) {
		int r = atoi(v);

		c->accept_reboot = (r == 1 || r == 2) ? r : 0;
	} else if (strcmp(k, "swdl_reject") == 0)
		c->swdl_reject = (strcmp(v, "1") == 0 || strcmp(v, "reject") == 0);
	else if (strcmp(k, "data_hold") == 0)
		c->data_hold = (strcmp(v, "1") == 0);
	else if (strcmp(k, "oam_oui") == 0) {
		uint8_t tmp[3];

		if (cfg_parse_hex(v, tmp, 3) == 0) {
			memcpy(c->oam_oui, tmp, sizeof(tmp));
			c->oam_oui_set = 1;
		}
	} else if (strcmp(k, "oam_vendor_info") == 0) {
		uint8_t tmp[4];

		if (cfg_parse_hex(v, tmp, 4) == 0) {
			memcpy(c->oam_vendor, tmp, sizeof(tmp));
			c->oam_vendor_set = 1;
		}
	} else if (strcmp(k, "oam_config") == 0) {
		uint8_t tmp = 0;

		if (cfg_parse_hex(v, &tmp, 1) == 0) {
			c->oam_cfg = tmp;
			c->oam_cfg_set = 1;
		}
	} else if (strcmp(k, "tk_fw_ver") == 0) {
		uint8_t tmp[2];

		if (cfg_parse_hex(v, tmp, 2) == 0) {
			memcpy(c->tk_fw, tmp, sizeof(tmp));
			c->tk_fw_set = 1;
		}
	}
	else if (strcmp(k, "tk_name") == 0)
		copy_str(c->tk_name, sizeof(c->tk_name), v);
}

static void cfg_defaults(struct oamd_cfg *c)
{
	memset(c, 0, sizeof(*c));
	copy_str(c->mode, sizeof(c->mode), "epon");
	c->ctc_oui[0] = 0x11;
	c->ctc_oui[1] = 0x11;
	c->ctc_oui[2] = 0x11;
	copy_str(c->vendor_id, sizeof(c->vendor_id), "DGSL");
	copy_str(c->model, sizeof(c->model), "HG32");
	copy_str(c->hw_ver, sizeof(c->hw_ver), "RTL9603D");
	copy_str(c->ext_model, sizeof(c->ext_model), "HG323DAC");
	c->laser = 0;		/* strictly OFF unless UCI says '1' */
	c->silent_mode = 1;
}

#if defined(USE_UCI) && USE_UCI
int cfg_load(struct oamd_cfg *c, const char *conf_dir)
{
	struct uci_context *ctx;
	struct uci_package *pkg = NULL;
	struct uci_section *sec;
	struct uci_element *e;

	cfg_defaults(c);
	ctx = uci_alloc_context();
	if (!ctx)
		return -1;
	if (conf_dir)
		uci_set_confdir(ctx, conf_dir);
	if (uci_load(ctx, "hg323dac", &pkg) != UCI_OK || !pkg) {
		if (pkg) {
			uci_unload(ctx, pkg);
			pkg = NULL;
		}
		if (uci_load(ctx, "gr6011", &pkg) != UCI_OK || !pkg) {
			if (pkg)
				uci_unload(ctx, pkg);
			uci_free_context(ctx);
			return -1;
		}
	}
	sec = uci_lookup_section(ctx, pkg, "pon");
	if (sec) {
		uci_foreach_element(&sec->options, e) {
			struct uci_option *o = uci_to_option(e);

			if (o->type == UCI_TYPE_STRING && o->v.string)
				apply_kv(c, e->name, o->v.string);
		}
	}
	uci_unload(ctx, pkg);
	uci_free_context(ctx);

	if (!(c->mac[0] | c->mac[1] | c->mac[2] | c->mac[3] | c->mac[4] | c->mac[5]))
		return -1;
	return 0;
}
#else
static char *trim(char *s)
{
	size_t n;

	while (*s && isspace((unsigned char)*s))
		s++;
	n = strlen(s);
	while (n > 0 && isspace((unsigned char)s[n - 1]))
		s[--n] = '\0';
	if (n >= 2 && ((s[0] == '\'' && s[n - 1] == '\'') ||
		       (s[0] == '"' && s[n - 1] == '"'))) {
		s[n - 1] = '\0';
		s++;
	}
	return s;
}

static FILE *cfg_open_file(const char *conf_dir)
{
	static const char *const names[2] = { "hg323dac", "gr6011" };
	const char *dir = conf_dir ? conf_dir : "/etc/config";
	char path[256];
	unsigned i;

	for (i = 0; i < 2; i++) {
		int n = snprintf(path, sizeof(path), "%s/%s", dir, names[i]);

		if (n > 0 && n < (int)sizeof(path)) {
			FILE *fp = fopen(path, "r");

			if (fp)
				return fp;
		}
	}
	return NULL;
}

static int cfg_parse_section(char *p)
{
	char *t = trim(p + 7);
	char *name = strpbrk(t, " \t");

	if (!name)
		return strcmp(t, "pon") == 0;
	*name++ = '\0';
	return strcmp(trim(t), "pon") == 0 && strcmp(trim(name), "pon") == 0;
}

static void cfg_parse_option(struct oamd_cfg *c, char *p)
{
	char *k = p + 7, *v;

	while (*k && isspace((unsigned char)*k))
		k++;
	v = k;
	while (*v && !isspace((unsigned char)*v))
		v++;
	if (!*v)
		return;
	*v++ = '\0';
	apply_kv(c, k, trim(v));
}

int cfg_load(struct oamd_cfg *c, const char *conf_dir)
{
	char line[256];
	FILE *fp;
	int in_pon = 0;

	cfg_defaults(c);
	fp = cfg_open_file(conf_dir);
	if (!fp)
		return -1;
	while (fgets(line, sizeof(line), fp)) {
		char *p = trim(line);

		if (p[0] == '#' || p[0] == '\0')
			continue;
		if (strncmp(p, "config ", 7) == 0)
			in_pon = cfg_parse_section(p);
		else if (in_pon && strncmp(p, "option ", 7) == 0)
			cfg_parse_option(c, p);
	}
	fclose(fp);
	if (!(c->mac[0] | c->mac[1] | c->mac[2] | c->mac[3] | c->mac[4] | c->mac[5]))
		return -1;
	return 0;
}
#endif
