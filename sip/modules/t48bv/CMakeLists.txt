# SPDX-License-Identifier: AGPL-3.0-or-later
# Built into baresip by sip/build.sh (APP_MODULES_DIR=sip/modules). The
# codecs themselves are Broadcom's, which sip/broadvoice/prepare.sh makes
# ready in BROADVOICE_SRC.
project(t48bv)

include(${CMAKE_CURRENT_SOURCE_DIR}/../../broadvoice/broadvoice.cmake)
broadvoice_sources(BV_SRCS)
broadvoice_flags(16 BV16_FLAGS)
broadvoice_flags(32 BV32_FLAGS)
set_source_files_properties(bv16.c PROPERTIES COMPILE_OPTIONS "${BV16_FLAGS}")
set_source_files_properties(bv32.c PROPERTIES COMPILE_OPTIONS "${BV32_FLAGS}")

set(SRCS t48bv.c bv16.c bv32.c ${BV_SRCS})

if(STATIC)
    add_library(${PROJECT_NAME} OBJECT ${SRCS})
else()
    add_library(${PROJECT_NAME} MODULE ${SRCS})
endif()
