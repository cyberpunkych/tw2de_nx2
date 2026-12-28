# plume (UnleashedRecomp-NX's Switch patches; tw2de: the deko3d back end).
# tw2de (2026-10-29): the Switch's deko3d back end only. plume's other back ends (Vulkan, D3D12, Metal), its SDL,
# D3D12 Agility SDK and Apple options, the static NVK driver and the examples are gone with the PC build. The Vulkan
# headers stay (the renderer's code names Vulkan types in branches it never takes on the console).
cmake_minimum_required(VERSION 3.20)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_VISIBILITY_PRESET hidden)

project(plume)

set(PLUME_SWITCH_DEVKITPRO "/opt/devkitpro" CACHE PATH "devkitPro root for Switch builds")
set(PLUME_SWITCH_UAM_DIR "" CACHE PATH "uam source (tw2de: app/thirdparty/uam)")
if(EXISTS "${PLUME_SWITCH_DEVKITPRO}/libounce/include/switch.h")
    message(STATUS "Plume - Building with backends: deko3d, Vulkan/OunceVK")
else()
    message(STATUS "Plume - Building with backends: deko3d")
endif()

# Create target (its sources below: the deko3d back end)
add_library(plume STATIC plume_vulkan.h)

# Include directories
# OunceVK headers must be searched before the vendored Vulkan headers.
if(EXISTS "${PLUME_SWITCH_DEVKITPRO}/portlibs/switch2/include/vulkan/vulkan.h")
    target_include_directories(plume BEFORE PUBLIC
        "${PLUME_SWITCH_DEVKITPRO}/portlibs/switch2/include"
    )
endif()
target_include_directories(plume PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_CURRENT_SOURCE_DIR}/contrib/volk
    ${CMAKE_CURRENT_SOURCE_DIR}/contrib/Vulkan-Headers/include
    ${CMAKE_CURRENT_SOURCE_DIR}/contrib/VulkanMemoryAllocator/include
)

target_compile_definitions(plume PUBLIC
    __SWITCH__
    NX
    VK_USE_PLATFORM_VI_NN
)
if(EXISTS "${PLUME_SWITCH_DEVKITPRO}/libounce/include/switch.h")
    set(PLUME_SWITCH_NX_ROOT "${PLUME_SWITCH_DEVKITPRO}/libounce")
    target_include_directories(plume PUBLIC
        "${PLUME_SWITCH_NX_ROOT}/include"
        "${PLUME_SWITCH_DEVKITPRO}/portlibs/switch2/include"
        "${PLUME_SWITCH_DEVKITPRO}/portlibs/switch/include"
    )
else()
    set(PLUME_SWITCH_NX_ROOT "${PLUME_SWITCH_DEVKITPRO}/libnx")
    target_include_directories(plume PUBLIC
        "${PLUME_SWITCH_NX_ROOT}/include"
        "${PLUME_SWITCH_DEVKITPRO}/portlibs/switch/include"
    )
endif()
# tw2de: no LSFG-VK; plume_lsfg_stub.cpp declines frame generation (the bridge header is next to plume's sources).
target_include_directories(plume PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
target_sources(plume PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/plume_lsfg_stub.cpp")
target_compile_features(plume PUBLIC cxx_std_20)
# No Vulkan driver: the parent links stubs that answer "not available" (sdk/src/ui/switch_vulkan_stubs.c).
target_link_libraries(plume PUBLIC zstd z nx)

# deko3d.h and libdeko3d.a are installed only by the Switch 1 deko3d package, under libnx/.
# libounce does not ship a deko3d replacement. The header path is a compile definition so
# libnx/include stays off the include path and switch.h continues to come from libounce.
if(EXISTS "${PLUME_SWITCH_DEVKITPRO}/libounce/include/switch.h")
    target_compile_definitions(plume PUBLIC
        "PLUME_DEKO3D_HEADER=\"${PLUME_SWITCH_DEVKITPRO}/libnx/include/deko3d.h\"")
endif()

# tw2de (2026-10-17): the deko3d back end (plume_deko3d*.cpp, tw2de docs/deko3d-renderer.md): devkitPro's
# deko3d and uam (PLUME_SWITCH_UAM_DIR: tw2de vendors SwitchWakerHD's patched copy, whose CMake builds the static
# uamlib for the Switch when NX_ROOT is set).
# tw2de (2026-10-30): uam is left out of link-time optimisation (TW2DE_LTO): compiled to machine code at its
# own -O2, without -fipa-pta, as in the builds without LTO. With it, Mesa's GLSL front end came out wrong (the O3 LTO
# build's pre-pass: every variant failed in the header's saturate / select, "parameter `x` must be a shader input";
# the same shaders compiled with the build without LTO). uam runs for shader compiles only, not per frame.
if(NOT EXISTS "${PLUME_SWITCH_UAM_DIR}/CMakeLists.txt")
    message(FATAL_ERROR "plume's deko3d back end needs PLUME_SWITCH_UAM_DIR (uam's source): ${PLUME_SWITCH_UAM_DIR}")
endif()
if(NOT TARGET uamlib)
    set(NX_ROOT "${PLUME_SWITCH_NX_ROOT}")
    add_subdirectory("${PLUME_SWITCH_UAM_DIR}" "${CMAKE_CURRENT_BINARY_DIR}/uam")
endif()
if(TW2DE_LTO)
    target_compile_options(uamlib PRIVATE $<$<COMPILE_LANGUAGE:C,CXX>:-fno-lto> $<$<COMPILE_LANGUAGE:C,CXX>:-fno-ipa-pta>)
endif()
target_sources(plume PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/plume_deko3d.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/plume_deko3d_commands.cpp")
target_compile_definitions(plume PUBLIC PLUME_DEKO3D=1)
target_include_directories(plume PRIVATE "${PLUME_SWITCH_UAM_DIR}")
# PLUME_DEKO3D_DEBUG: devkitPro's debug deko3d (libdeko3dd.a), which checks every call's input and reports through
# the device's debug callback (plume_deko3d's log): for tests, slower.
option(PLUME_DEKO3D_DEBUG "Link the debug deko3d library (input checks)" OFF)
if(PLUME_DEKO3D_DEBUG)
    set(plume_deko3d_lib "${PLUME_SWITCH_DEVKITPRO}/libnx/lib/libdeko3dd.a")
    # and guard bytes after every memory block, checked at each submission (plume_deko3d.cpp makeBlock)
    target_compile_definitions(plume PRIVATE PLUME_DEKO3D_GUARDS=1)
else()
    set(plume_deko3d_lib "${PLUME_SWITCH_DEVKITPRO}/libnx/lib/libdeko3d.a")
endif()
target_link_libraries(plume PUBLIC uamlib "${plume_deko3d_lib}" nx)
message(STATUS "plume: deko3d back end with uam from ${PLUME_SWITCH_UAM_DIR}")

# Switch 2: restore plume's Vulkan backend and link OunceVK. deko3d stays in the
# archive for now; the renderer selection decides which backend boots.
if(EXISTS "${PLUME_SWITCH_DEVKITPRO}/portlibs/switch2/lib/libvulkan.a")
    target_sources(plume PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/plume_vulkan.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/plume_vulkan_tw2de.cpp")
    target_compile_definitions(plume PUBLIC PLUME_SWITCH_OUNCEVK=1)
    target_link_libraries(plume PUBLIC vulkan)
    message(STATUS "plume: Vulkan backend linked to OunceVK")
endif()
