# Switch 2 / ounce: flags the Switch 1 toolchain set and ounce's Switch2.cmake does not.
# Required to compile the vendored fmt/spdlog against libounce/newlib:
#   _GNU_SOURCE          fileno, fdopen, putc_unlocked, fwrite_unlocked
#   SPDLOG_NO_TZ_OFFSET  Horizon tm has no tm_gmtoff
#   NX                   same define the Switch 1 toolchain passed
if(NOT DEFINED TW2DE_SWITCH2_OUNCE_FLAGS_INCLUDED)
    set(TW2DE_SWITCH2_OUNCE_FLAGS_INCLUDED TRUE)
    add_compile_definitions(_GNU_SOURCE SPDLOG_NO_TZ_OFFSET NX)
endif()
