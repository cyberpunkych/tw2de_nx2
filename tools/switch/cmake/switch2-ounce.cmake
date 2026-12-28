# Nintendo Switch 2 / ounce-devkit toolchain for tw2de.
# Wraps libounce's Switch2.cmake and sets the ReXGlue Switch cache flag the
# app and SDK expect from the Switch 1 toolchain file.
#
# Usage:
#   source $DEVKITPRO/switch2vars.sh
#   cmake -DCMAKE_TOOLCHAIN_FILE=tools/switch/cmake/switch2-ounce.cmake ...

if(NOT DEFINED DEVKITPRO)
    if(DEFINED ENV{DEVKITPRO})
        set(DEVKITPRO "$ENV{DEVKITPRO}")
    else()
        set(DEVKITPRO "/opt/devkitpro")
    endif()
endif()

include("${DEVKITPRO}/libounce/cmake/Switch2.cmake")

set(REXGLUE_PLATFORM_SWITCH ON CACHE BOOL "Build rexglue for Nintendo Switch / libounce" FORCE)
