################################################################################
#
# t48-tls: the TLS helper for apps, from tls/ in this repo
#
################################################################################
# SPDX-License-Identifier: GPL-2.0-or-later

T48_TLS_VERSION = local
T48_TLS_SITE = $(BR2_EXTERNAL_T48S_PATH)/../tls
T48_TLS_SITE_METHOD = local
T48_TLS_LICENSE = AGPL-3.0-or-later
T48_TLS_DEPENDENCIES = mbedtls

define T48_TLS_BUILD_CMDS
	$(TARGET_MAKE_ENV) CFLAGS="$(TARGET_CFLAGS)" $(MAKE) -B -C $(@D) CC="$(TARGET_CC)" O=build-br build-br/t48-tls
endef

define T48_TLS_INSTALL_TARGET_CMDS
	$(INSTALL) -D -m 0755 $(@D)/build-br/t48-tls $(TARGET_DIR)/usr/bin/t48-tls
endef

$(eval $(generic-package))
