cmake_minimum_required(VERSION 3.20)
project(hive_cell_gba_emu C CXX)

set(HIVE_CELL_VERSION "0.0.0+hive.0" CACHE STRING "upstream version + hive revision")
set(HIVE_ABI_INCLUDE "${CMAKE_CURRENT_LIST_DIR}/../../../hive-abi/include" CACHE PATH "hive-abi/include")

set(UP "${CMAKE_CURRENT_LIST_DIR}/upstream/GBA.emu/src")
set(PATCHED "${CMAKE_CURRENT_BINARY_DIR}/patched")
include("${CMAKE_CURRENT_LIST_DIR}/cmake/patch_core.cmake")
hive_patch_core("${UP}" "${PATCHED}")

set(CORE_SOURCES
  core/gba/gbaCpuThumb.cpp core/gba/internal/gbaBios.cpp core/gba/gbaCheats.cpp
  core/gba/gbaMode0.cpp core/gba/gbaMode1.cpp core/gba/gbaMode2.cpp core/gba/gbaMode3.cpp
  core/gba/gbaMode4.cpp core/gba/gbaMode5.cpp core/gba/gbaEeprom.cpp core/gba/gbaFlash.cpp
  core/gba/gbaCpuArm.cpp core/gba/gba.cpp core/gba/gbaRtc.cpp core/gba/gbaSound.cpp
  core/gba/internal/gbaSram.cpp core/base/patch.cpp
  core/apu/Gb_Apu.cpp core/apu/Gb_Oscs.cpp core/apu/Blip_Buffer.cpp core/apu/Multi_Buffer.cpp core/apu/Gb_Apu_State.cpp)
list(TRANSFORM CORE_SOURCES PREPEND "${PATCHED}/")

add_library(hive_gba_emu SHARED ${CORE_SOURCES} src/hive_gbaemu.cc)
set_target_properties(hive_gba_emu PROPERTIES CXX_STANDARD 23 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS ON)
target_compile_definitions(hive_gba_emu PRIVATE HIVE_CELL_VERSION="${HIVE_CELL_VERSION}" NO_LINK C_CORE)  # C_CORE: portable C CPU core instead of x86 asm
target_include_directories(hive_gba_emu PRIVATE
  src/shim "${PATCHED}" "${UP}" "${UP}/main" "${PATCHED}/core" "${HIVE_ABI_INCLUDE}")
target_compile_options(hive_gba_emu PRIVATE -fvisibility=hidden -fno-strict-aliasing -w)
target_link_options(hive_gba_emu PRIVATE -Wl,--exclude-libs,ALL)

# Same smoke host as the mGBA cell: it only talks hive-abi.
add_executable(smoke_host ../mgba/tests/smoke_host.c)
target_include_directories(smoke_host PRIVATE "${HIVE_ABI_INCLUDE}")
target_link_libraries(smoke_host PRIVATE ${CMAKE_DL_LIBS})