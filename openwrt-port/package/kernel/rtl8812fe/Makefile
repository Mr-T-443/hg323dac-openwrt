# SPDX-License-Identifier: GPL-2.0-only

include $(TOPDIR)/rules.mk

PKG_NAME:=rtl8812fe
PKG_RELEASE:=1
PKG_LICENSE:=GPL-2.0-only

include $(INCLUDE_DIR)/kernel.mk
include $(INCLUDE_DIR)/package.mk

define KernelPackage/rtl8812fe
  SUBMENU:=Wireless Drivers
  TITLE:=Realtek RTL8812FR PCIe probe (10ec:f812)
  DEFAULT:=n
  DEPENDS:=@PCI_SUPPORT +kmod-mac80211
  FILES:=$(PKG_BUILD_DIR)/rtl8812fe.ko
endef

define KernelPackage/rtl8812fe/description
  Report PCI BAR2 metadata and leave the device unbound.
  This diagnostic module does not enable the radio.
endef

define Build/Prepare
	$(INSTALL_DIR) $(PKG_BUILD_DIR)
	$(CP) ./src/. $(PKG_BUILD_DIR)/
endef

define Build/Compile
	+$(KERNEL_MAKE) M="$(PKG_BUILD_DIR)" modules
endef

$(eval $(call KernelPackage,rtl8812fe))
