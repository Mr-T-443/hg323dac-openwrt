# SPDX-License-Identifier: GPL-2.0-only
include $(TOPDIR)/rules.mk
include $(INCLUDE_DIR)/kernel.mk

PKG_NAME:=rtl8812fe
PKG_RELEASE:=1
PKG_LICENSE:=GPL-2.0-only

PKG_BUILD_DEPENDS:=mac80211

include $(INCLUDE_DIR)/package.mk

define KernelPackage/rtl8812fe
  SUBMENU:=Wireless Drivers
  TITLE:=Realtek RTL8812FR (5 GHz 2T2R PCIe) mac80211 driver
  DEPENDS:=@PCI_SUPPORT +kmod-mac80211 +@DRIVER_11AC_SUPPORT
  FILES:=$(PKG_BUILD_DIR)/rtl8812fe.ko
  AUTOLOAD:=$(call AutoProbe,rtl8812fe)
endef

define KernelPackage/rtl8812fe/description
 Native Linux mac80211 PCIe driver for the Realtek RTL8812FR 5 GHz
 802.11a/n/ac 2T2R radio (RFE type 0, F12C unit calibration loader,
 non-DFS channels 36-48/149-165, 20/40/80 MHz, mac80211 software crypto).
endef

NOSTDINC_FLAGS := \
	$(KERNEL_NOSTDINC_FLAGS) \
	-I$(PKG_BUILD_DIR) \
	-I$(STAGING_DIR)/usr/include/mac80211-backport/uapi \
	-I$(STAGING_DIR)/usr/include/mac80211-backport \
	-I$(STAGING_DIR)/usr/include/mac80211/uapi \
	-I$(STAGING_DIR)/usr/include/mac80211 \
	-include backport/autoconf.h \
	-include backport/backport.h \
	-DCONFIG_MAC80211_MESH

define Build/Prepare
	$(INSTALL_DIR) $(PKG_BUILD_DIR)
	$(CP) ./src/. $(PKG_BUILD_DIR)/
endef

define Build/Compile
	$(KERNEL_MAKE) M="$(PKG_BUILD_DIR)" \
		NOSTDINC_FLAGS="$(NOSTDINC_FLAGS)" \
		KBUILD_EXTRA_SYMBOLS="$(PKG_SYMVERS_DIR)/mac80211.symvers" \
		modules
endef

$(eval $(call KernelPackage,rtl8812fe))
