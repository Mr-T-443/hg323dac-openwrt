# SPDX-License-Identifier: GPL-2.0-or-later

include $(TOPDIR)/rules.mk

PKG_NAME:=oamd
PKG_VERSION:=24.0
PKG_RELEASE:=1
PKG_LICENSE:=GPL-2.0-or-later

include $(INCLUDE_DIR)/package.mk

define Package/oamd
  SECTION:=net
  CATEGORY:=Network
  TITLE:=EPON OAM daemon (CTC/TK/KT) for Netlink HG323DAC (RTL9607C)
  DEPENDS:=+libuci
endef

define Package/oamd/description
  Lightweight C11 IEEE 802.3ah EPON OAM daemon using untouched odi-oss PR #578
  protocol modules with a /dev/pon0epon transport and UCI configuration
  (/etc/config/gr6011). Optical laser TX stays OFF unless explicitly opted in.
endef

define Build/Compile
	$(MAKE) -C $(PKG_BUILD_DIR) \
		CC="$(TARGET_CC)" \
		CFLAGS="$(TARGET_CPPFLAGS) $(TARGET_CFLAGS) -std=gnu11 -Os -Wall -Wextra -D_POSIX_C_SOURCE=200809L -DUSE_UCI=1" \
		LDFLAGS="$(TARGET_LDFLAGS)" \
		LIBS="-luci"
endef

define Package/oamd/install
	$(INSTALL_DIR) $(1)/usr/sbin $(1)/etc/init.d
	$(INSTALL_BIN) $(PKG_BUILD_DIR)/oamd $(1)/usr/sbin/oamd
	$(INSTALL_BIN) ./files/oamd.init $(1)/etc/init.d/oamd
endef

$(eval $(call BuildPackage,oamd))
