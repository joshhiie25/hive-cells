cmake_minimum_required(VERSION 3.16)
project(hive_cell_genesis_plus_gx C)

set(HIVE_CELL_VERSION "2026.11.11+hive.0" CACHE STRING "upstream snapshot date + hive revision")
set(HIVE_ABI_INCLUDE "${CMAKE_CURRENT_LIST_DIR}/../../../hive-abi/include" CACHE PATH "hive-abi/include")

# The core (upstream/core) plus the few libretro-common files its osd.h and Sega CD code use. libretro.c itself
# (the libretro frontend) is not built: src/hive_genesis.c is the host layer. Mirrors upstream/libretro/Makefile.common
# without CHD, Tremor, zlib and the Sega CD audio decoders.
set(U "${CMAKE_CURRENT_LIST_DIR}/upstream")
set(COMM "${U}/libretro/libretro-common")
set(CORE_DIRS core core/z80 core/m68k core/ntsc core/sound core/input_hw core/cd_hw core/cart_hw core/cart_hw/svp)
set(SOURCES src/hive_genesis.c "${U}/libretro/scrc32.c"
    "${COMM}/streams/file_stream.c" "${COMM}/streams/file_stream_transforms.c" "${COMM}/compat/fopen_utf8.c"
    "${COMM}/compat/compat_strl.c" "${COMM}/encodings/encoding_utf.c" "${COMM}/vfs/vfs_implementation.c")
foreach(d ${CORE_DIRS})
  file(GLOB c CONFIGURE_DEPENDS "${U}/${d}/*.c")
  list(APPEND SOURCES ${c})
endforeach()

add_library(hive_genesis_plus_gx SHARED ${SOURCES})
set_target_properties(hive_genesis_plus_gx PROPERTIES C_STANDARD 99 C_EXTENSIONS ON)
target_compile_definitions(hive_genesis_plus_gx PRIVATE HIVE_CELL_VERSION="${HIVE_CELL_VERSION}"
  USE_16BPP_RENDERING FRONTEND_SUPPORTS_RGB565 LSB_FIRST BYTE_ORDER=LITTLE_ENDIAN MAXROMSIZE=33554432
  ENABLE_SUB_68K_ADDRESS_ERROR_EXCEPTIONS "INLINE=static inline")
if(CMAKE_SYSTEM_PROCESSOR MATCHES "aarch64|arm64|ARM64")
  target_compile_definitions(hive_genesis_plus_gx PRIVATE ALIGN_LONG)  # the port's setting for ARM
endif()
target_include_directories(hive_genesis_plus_gx PRIVATE "${U}/libretro" "${COMM}/include" "${HIVE_ABI_INCLUDE}"
  "${U}/core" "${U}/core/z80" "${U}/core/m68k" "${U}/core/ntsc" "${U}/core/sound" "${U}/core/input_hw"
  "${U}/core/cd_hw" "${U}/core/cart_hw" "${U}/core/cart_hw/svp" "${U}/core/sound/minimp3")
target_compile_options(hive_genesis_plus_gx PRIVATE -fvisibility=hidden -fno-strict-aliasing -w -fomit-frame-pointer)
target_link_libraries(hive_genesis_plus_gx PRIVATE m)
target_link_options(hive_genesis_plus_gx PRIVATE -Wl,--exclude-libs,ALL)

add_executable(smoke_md tests/smoke_md.c)
target_include_directories(smoke_md PRIVATE "${HIVE_ABI_INCLUDE}")
if(UNIX)
  target_link_libraries(smoke_md PRIVATE ${CMAKE_DL_LIBS})
endif()