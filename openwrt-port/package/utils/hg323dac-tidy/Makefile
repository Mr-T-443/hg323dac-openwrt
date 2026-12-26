# SPDX-License-Identifier: GPL-2.0-only

include $(TOPDIR)/rules.mk

PKG_NAME:=hg323dac-tidy
PKG_VERSION:=1.0.0
PKG_RELEASE:=2
PKG_LICENSE:=GPL-2.0-only

include $(INCLUDE_DIR)/package.mk

define Package/hg323dac-tidy
  SECTION:=utils
  CATEGORY:=Utilities
  TITLE:=Lightweight threshold-gated RAM and /tmp hygiene tool for HG323DAC v4.1
  DEPENDS:=
endef

define Package/hg323dac-tidy/description
  Tiny standalone C11 utility that checks MemAvailable, Dirty pages, Cached,
  SReclaimable, conntrack utilization, and /tmp usage. Reclaims caches only
  when MemAvailable drops below configured thresholds with a RAM-only cooldown,
  avoiding unnecessary SPI-NOR wear. Zero external libraries.
endef

define Build/Prepare
	$(INSTALL_DIR) $(PKG_BUILD_DIR)
	$(CP) ./src/* $(PKG_BUILD_DIR)/
endef

define Build/Compile
	$(TARGET_CC) $(TARGET_CPPFLAGS) $(TARGET_CFLAGS) \
		-std=c11 -Os -Wall -Wextra -Werror \
		-ffunction-sections -fdata-sections \
		$(PKG_BUILD_DIR)/hg323dac_tidy.c \
		$(TARGET_LDFLAGS) -Wl,--gc-sections \
		-o $(PKG_BUILD_DIR)/hg323dac-tidy
endef

define Package/hg323dac-tidy/install
	$(INSTALL_DIR) $(1)/usr/sbin
	$(INSTALL_BIN) $(PKG_BUILD_DIR)/hg323dac-tidy $(1)/usr/sbin/hg323dac-tidy
endef

$(eval $(call BuildPackage,hg323dac-tidy))
