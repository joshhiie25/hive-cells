cmake_minimum_required(VERSION 3.16)
project(hive_cell_fbneo C CXX)

set(HIVE_CELL_VERSION "0.0.0+hive.0" CACHE STRING "upstream tag + hive revision")
set(HIVE_ABI_INCLUDE "${CMAKE_CURRENT_LIST_DIR}/../../../hive-abi/include" CACHE PATH "hive-abi/include")
# output of tools/gen_headers.py (driverlist.h, ctv.h, m68kops.c ...): generated, never committed
set(FBNEO_GEN "" CACHE PATH "generated headers")
if(NOT FBNEO_GEN)
  message(FATAL_ERROR "run tools/gen_headers.py --out <dir> and pass -DFBNEO_GEN=<dir>")
endif()

# FBNeo's own makefile.headless (the frontend without a UI) decides which files make the core: tools/gen_sources.py
set(U "${CMAKE_CURRENT_LIST_DIR}/upstream")
include("${CMAKE_CURRENT_LIST_DIR}/sources.cmake")
list(TRANSFORM FBNEO_SOURCES PREPEND "${U}/")
list(TRANSFORM FBNEO_INCLUDE_DIRS PREPEND "${U}/")

add_library(hive_fbneo SHARED src/hive_fbneo.c src/fb_paths.cpp ${FBNEO_SOURCES}
  "${U}/src/cpu/m68k/m68kcpu.c" "${FBNEO_GEN}/m68kops.c")
target_include_directories(hive_fbneo PRIVATE ${FBNEO_INCLUDE_DIRS} "${FBNEO_GEN}" "${HIVE_ABI_INCLUDE}")
target_compile_definitions(hive_fbneo PRIVATE HIVE_CELL_VERSION="${HIVE_CELL_VERSION}"
  BUILD_HEADLESS INCLUDE_FLACMP3_SUPPORT USE_SPEEDHACKS FILENAME=fbneo USE_FILE32API HAVE_UNISTD_H
  NO_VIZ _LARGEFILE64_SOURCE=0 _FILE_OFFSET_BITS=64 CHDR_SYSTEM_ZLIB
  INCLUDE_7Z_SUPPORT _7ZIP_PPMD_SUPPPORT _7ZIP_ST LSB_FIRST)
# upstream builds with gcc and its own warning set: the code is theirs, so the noise is too
target_compile_options(hive_fbneo PRIVATE -w -fvisibility=hidden -O2 -fomit-frame-pointer -ffunction-sections -fdata-sections
  $<$<COMPILE_LANGUAGE:C>:-std=gnu99> $<$<COMPILE_LANGUAGE:CXX>:-fpermissive -Wno-narrowing -fno-strict-aliasing>)
target_link_libraries(hive_fbneo PRIVATE m)
# ~800k pointers in the driver tables make 18 MB of relocations; packed (Android format) they are ~1 MB. Needs Android 9 (API 28).
target_link_options(hive_fbneo PRIVATE -Wl,--exclude-libs,ALL -Wl,--gc-sections -Wl,-z,max-page-size=16384 -Wl,--pack-dyn-relocs=android)
add_executable(smoke_fbneo tests/smoke_fbneo.c)
target_include_directories(smoke_fbneo PRIVATE "${HIVE_ABI_INCLUDE}")
target_link_libraries(smoke_fbneo PRIVATE ${CMAKE_DL_LIBS})
