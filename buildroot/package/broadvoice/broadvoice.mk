################################################################################
#
# broadvoice: BroadVoice16 and BroadVoice32's source, for baresip's t48bv
#
################################################################################
# SPDX-License-Identifier: GPL-2.0-or-later

BROADVOICE_VERSION = 1.2
BROADVOICE_SITE = https://github.com/marrold/BroadVoice/releases/download/v$(BROADVOICE_VERSION)-stock
BROADVOICE_SOURCE = BroadVoice32OpenSource.v$(BROADVOICE_VERSION).zip
BROADVOICE_EXTRA_DOWNLOADS = BroadVoice16OpenSource.v$(BROADVOICE_VERSION).zip
BROADVOICE_LICENSE = LGPL-2.1
BROADVOICE_LICENSE_FILES = COPYING
BROADVOICE_INSTALL_TARGET = NO

# sip/build.sh's preparation, from the zips just downloaded (and checked
# against broadvoice.hash): taken apart, our basic operators put in and
# patched, in $(@D). baresip compiles it (BROADVOICE_SRC).
define BROADVOICE_EXTRACT_CMDS
	sh $(BR2_EXTERNAL_T48S_PATH)/../sip/broadvoice/prepare.sh $(BROADVOICE_DL_DIR) $(@D)
endef

$(eval $(generic-package))
