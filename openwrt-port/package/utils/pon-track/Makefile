# SPDX-License-Identifier: GPL-2.0-only

include $(TOPDIR)/rules.mk

PKG_NAME:=pon-track
PKG_VERSION:=1.0.0
PKG_RELEASE:=1
PKG_LICENSE:=GPL-2.0-only

include $(INCLUDE_DIR)/package.mk

define Package/pon-track
  SECTION:=utils
  CATEGORY:=Utilities
  TITLE:=Lightweight chronyc-tracking-style EPON telemetry CLI
  DEPENDS:=
endef

define Package/pon-track/description
  Tiny standalone C11 utility that reads rtl9603d-pon debugfs, oamd status,
  gn25l95 hwmon DDM, SoC thermal, pon0/lan1 stats, IRQ affinity, and RAM
  into a compact chronyc-tracking-style view. Zero external libraries.
endef

define Build/Prepare
	$(INSTALL_DIR) $(PKG_BUILD_DIR)
	$(CP) ./src/* $(PKG_BUILD_DIR)/
endef

define Build/Compile
	$(TARGET_CC) $(TARGET_CPPFLAGS) $(TARGET_CFLAGS) \
		-std=c11 -Os -Wall -Wextra -Werror \
		-ffunction-sections -fdata-sections \
		$(PKG_BUILD_DIR)/pon_track.c \
		$(TARGET_LDFLAGS) -Wl,--gc-sections \
		-o $(PKG_BUILD_DIR)/pon-track
endef

define Package/pon-track/install
	$(INSTALL_DIR) $(1)/usr/sbin
	$(INSTALL_BIN) $(PKG_BUILD_DIR)/pon-track $(1)/usr/sbin/pon-track
endef

$(eval $(call BuildPackage,pon-track))
