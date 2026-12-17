# SPDX-License-Identifier: AGPL-3.0-or-later
#
# BroadVoice16 and BroadVoice32 for a CMake target (sip/modules/t48bv):
#
#   include(${CMAKE_CURRENT_SOURCE_DIR}/../../broadvoice/broadvoice.cmake)
#   broadvoice_sources(BV_SRCS)          the codecs' C files, with their flags
#   broadvoice_flags(16 BV16_FLAGS)      a file of yours that includes BV16's
#
# BROADVOICE_SRC is the codecs' source as prepare.sh makes it (sip/build.sh
# and Buildroot's broadvoice package pass it). Call both in the directory
# that makes the target: the flags are source file properties, which CMake
# keeps per directory. Each codec's files have their own include path (the
# two bvcommon/ differ) and names.h, which renames all their globals;
# sources.sh lists the same files.

set(BROADVOICE_DIR ${CMAKE_CURRENT_LIST_DIR})
set(BROADVOICE_SRC "" CACHE PATH "BroadVoice source, made by sip/broadvoice/prepare.sh")
if(NOT EXISTS "${BROADVOICE_SRC}/bv32/bv32/bv32.h")
    message(FATAL_ERROR "BROADVOICE_SRC (${BROADVOICE_SRC}) is not a tree made by sip/broadvoice/prepare.sh")
endif()

function(broadvoice_flags codec out)
    set(${out}
        "-I${BROADVOICE_DIR}/bv${codec};-I${BROADVOICE_SRC}/bv${codec}/bv${codec};-I${BROADVOICE_SRC}/bv${codec}/bvcommon;-DWMOPS=0"
        PARENT_SCOPE)
endfunction()

function(broadvoice_sources out)
    # ours: the basic operators, the same for both (their typedef.h agree)
    set(all ${BROADVOICE_DIR}/basop/basop.c)
    set_source_files_properties(${BROADVOICE_DIR}/basop/basop.c PROPERTIES
        COMPILE_OPTIONS "-I${BROADVOICE_SRC}/bv32/bvcommon")
    foreach(codec 16 32)
        file(GLOB srcs ${BROADVOICE_SRC}/bv${codec}/bv${codec}/*.c
                       ${BROADVOICE_SRC}/bv${codec}/bvcommon/*.c)
        list(FILTER srcs EXCLUDE REGEX "/(bv|g192)\\.c$")
        broadvoice_flags(${codec} flags)
        # Broadcom's code, as it is: its warnings are not ours to fix. -O2
        # whatever the build's own: on the phone -Os costs a fifth more
        # (BroadVoice32's encoder 36% of the CPU, against 30%)
        set_source_files_properties(${srcs} PROPERTIES COMPILE_OPTIONS
            "-include;${BROADVOICE_DIR}/bv${codec}/names.h;${flags};-O2;-w")
        list(APPEND all ${srcs})
    endforeach()
    set(${out} ${all} PARENT_SCOPE)
endfunction()
