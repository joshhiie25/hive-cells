cmake_minimum_required(VERSION 3.22)
project(hive_cell_scummvm C CXX)

# ScummVM has no CMake of its own: tools/build_scummvm.* runs its configure and make (null backend, the engines listed in cell.json)
# and leaves the objects in SCUMMVM_BUILD. This file only compiles the Hive backend and links everything into one library.
set(HIVE_CELL_VERSION "2026.4.0+hive.0" CACHE STRING "version string the cell reports")
set(SCUMMVM_BUILD "" CACHE PATH "directory where ScummVM's configure + make ran")
if(NOT SCUMMVM_BUILD)
    message(FATAL_ERROR "set -DSCUMMVM_BUILD=<ScummVM build directory> (see tools/build_scummvm.py)")
endif()

set(UP "${CMAKE_CURRENT_SOURCE_DIR}/upstream")
set(HIVE_ABI_INCLUDE "${CMAKE_CURRENT_SOURCE_DIR}/../../../hive-abi/include" CACHE PATH "hive-abi headers")

file(GLOB_RECURSE SCUMM_OBJS "${SCUMMVM_BUILD}/*.o")
list(FILTER SCUMM_OBJS EXCLUDE REGEX "backends/platform/null/")   # its main() and OSystem are replaced by src/hive_scummvm.cpp
file(GLOB_RECURSE SCUMM_LIBS "${SCUMMVM_BUILD}/*.a")
list(LENGTH SCUMM_OBJS NOBJ)
if(NOBJ LESS 100)
    message(FATAL_ERROR "no ScummVM objects found in ${SCUMMVM_BUILD}: run its make first")
endif()

add_library(hive_scummvm SHARED src/hive_scummvm.cpp ${SCUMM_OBJS})
set_target_properties(hive_scummvm PROPERTIES CXX_STANDARD 11 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_include_directories(hive_scummvm PRIVATE "${HIVE_ABI_INCLUDE}" "${SCUMMVM_BUILD}" "${UP}" "${UP}/engines")
# the same defines ScummVM's own Makefile gave the engines (config.mk): the backend must see the same config.h switches
target_compile_definitions(hive_scummvm PRIVATE HAVE_CONFIG_H USE_NULL_DRIVER POSIX HAS_FSEEKO_OFFT_64
    "HIVE_CELL_VERSION=\"${HIVE_CELL_VERSION}\"" "ENGINE_DATA_DIR=\"${UP}/dists/engine-data\"")
target_compile_options(hive_scummvm PRIVATE -O2 -fno-exceptions -fPIC -Wno-deprecated-declarations)
target_link_libraries(hive_scummvm PRIVATE ${SCUMM_LIBS} -lz -llog -landroid -lm)
target_link_options(hive_scummvm PRIVATE -static-libstdc++ -Wl,--gc-sections -Wl,-z,max-page-size=16384
    "-Wl,--version-script=${CMAKE_CURRENT_SOURCE_DIR}/exports.map")
