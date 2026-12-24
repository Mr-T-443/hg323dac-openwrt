# SPDX-License-Identifier: GPL-2.0-only
KDIR ?= /build/openwrt/build_dir/target-mips_24kc_musl/linux-realtek_rtl960x/linux-6.18.64
STAGING ?= /build/openwrt/staging_dir/target-mips_24kc_musl
SYMVERS ?= /build/openwrt/build_dir/target-mips_24kc_musl/linux-realtek_rtl960x/symvers/mac80211.symvers
ARCH ?= mips
CROSS_COMPILE ?= mips-openwrt-linux-musl-

BACKPORT_FLAGS := \
	-I$(CURDIR) \
	-I$(STAGING)/usr/include/mac80211-backport/uapi \
	-I$(STAGING)/usr/include/mac80211-backport \
	-I$(STAGING)/usr/include/mac80211/uapi \
	-I$(STAGING)/usr/include/mac80211 \
	-include backport/autoconf.h \
	-include backport/backport.h \
	-DCONFIG_MAC80211_MESH

all:
	$(MAKE) -C $(KDIR) M=$(CURDIR) ARCH=$(ARCH) CROSS_COMPILE=$(CROSS_COMPILE) \
		KBUILD_EXTRA_SYMBOLS=$(SYMVERS) NOSTDINC_FLAGS="-nostdinc $(BACKPORT_FLAGS)" modules

clean:
	$(MAKE) -C $(KDIR) M=$(CURDIR) ARCH=$(ARCH) CROSS_COMPILE=$(CROSS_COMPILE) clean
