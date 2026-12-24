# SPDX-License-Identifier: GPL-2.0-only
include $(TOPDIR)/rules.mk
include $(INCLUDE_DIR)/kernel.mk

PKG_NAME:=rtl8192fe
PKG_RELEASE:=1
PKG_LICENSE:=GPL-2.0-only

PKG_BUILD_DEPENDS:=mac80211

include $(INCLUDE_DIR)/package.mk

define KernelPackage/rtl8192fe
  SUBMENU:=Wireless Drivers
  TITLE:=Realtek RTL8192FE (2.4 GHz 2T2R PCIe) mac80211 driver
  DEPENDS:=@PCI_SUPPORT +kmod-mac80211 +rtl8192fu-firmware
  FILES:=$(PKG_BUILD_DIR)/rtl8192fe.ko
  AUTOLOAD:=$(call AutoProbe,rtl8192fe)
endef

define KernelPackage/rtl8192fe/description
 Native Linux mac80211 PCIe driver for the Realtek RTL8192FE 2.4 GHz
 802.11b/g/n 2T2R radio (RFE type 3, IN/ETSI calibration blob loader,
 HT20/HT40, A-MPDU, WPA2/WPA3-SAE via mac80211 software crypto, and
 dual-VIF AP/STA concurrency).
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
	mkdir -p $(PKG_BUILD_DIR)
	if [ -d "$(CURDIR)/src" ]; then \
		$(CP) $(CURDIR)/src/* $(PKG_BUILD_DIR)/; \
	else \
		$(CP) $(CURDIR)/../../../rtl8192fe/* $(PKG_BUILD_DIR)/; \
	fi
endef

define Build/Compile
	$(KERNEL_MAKE) M="$(PKG_BUILD_DIR)" \
		NOSTDINC_FLAGS="$(NOSTDINC_FLAGS)" \
		KBUILD_EXTRA_SYMBOLS="$(PKG_SYMVERS_DIR)/mac80211.symvers" \
		modules
endef

$(eval $(call KernelPackage,rtl8192fe))
