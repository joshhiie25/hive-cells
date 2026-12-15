cmake_minimum_required(VERSION 3.16)
project(hive_cell_pcsx_rearmed C ASM)

set(HIVE_CELL_VERSION "26.0.0+hive.0" CACHE STRING "upstream tag + hive revision")
set(HIVE_ABI_INCLUDE "${CMAKE_CURRENT_LIST_DIR}/../../../hive-abi/include" CACHE PATH "hive-abi/include")

# Built from the pieces PCSX-ReARMed's own Makefile lists for its arm64 libretro build (ari64 dynarec, gpu_neon, sync CD),
# minus frontend/libretro.c and libretro-common: src/hive_pcsx.c is the host layer. Android arm64 only (the dynarec is ARM).
set(U "${CMAKE_CURRENT_LIST_DIR}/upstream")
set(CORE
  cdriso cdrom cdrom-async cheat database decode_xa mdec misc plugins ppf psxbios psxcommon psxcounters psxdma psxhw
  psxinterpreter psxmem psxevents r3000a sio spu gpu pad gte gte_divider)
set(SOURCES src/hive_pcsx.c src/gte_nf.c
  "${U}/libpcsxcore/new_dynarec/new_dynarec.c" "${U}/libpcsxcore/new_dynarec/pcsxmem.c"
  "${U}/libpcsxcore/new_dynarec/emu_if.c" "${U}/libpcsxcore/new_dynarec/linkage_arm64.S"
  "${U}/plugins/dfsound/dma.c" "${U}/plugins/dfsound/freeze.c" "${U}/plugins/dfsound/registers.c"
  "${U}/plugins/dfsound/spu.c" "${U}/plugins/dfsound/out.c" "${U}/plugins/dfsound/nullsnd.c"
  "${U}/plugins/gpulib/gpu.c" "${U}/plugins/gpulib/vout_pl.c" "${U}/plugins/gpulib/prim.c"
  "${U}/plugins/gpu_neon/psx_gpu_if.c" "${U}/plugins/gpu_neon/psx_gpu/psx_gpu_simd.c"
  "${U}/frontend/cspace.c" "${U}/frontend/main.c" "${U}/frontend/plugin.c")
foreach(f ${CORE})
  list(APPEND SOURCES "${U}/libpcsxcore/${f}.c")
endforeach()

# the Makefile's revision.h is generated from git
file(WRITE "${CMAKE_BINARY_DIR}/gen/revision.h" "#define REV \"r26\"\n")

add_library(hive_pcsx_rearmed SHARED ${SOURCES})
set_target_properties(hive_pcsx_rearmed PROPERTIES C_STANDARD 99 C_EXTENSIONS ON)
target_compile_definitions(hive_pcsx_rearmed PRIVATE HIVE_CELL_VERSION="${HIVE_CELL_VERSION}"
  ARM NDEBUG GPU_NEON BUILTIN_GPU=neon P_HAVE_MMAP=1 P_HAVE_POSIX_MEMALIGN=1 DISABLE_MEM_LUTS=0 NO_FRONTEND)
target_include_directories(hive_pcsx_rearmed PRIVATE "${CMAKE_BINARY_DIR}/gen" "${U}" "${U}/include" "${HIVE_ABI_INCLUDE}")
target_compile_options(hive_pcsx_rearmed PRIVATE -fvisibility=hidden -fno-strict-aliasing -w -ffast-math -O2
  -fomit-frame-pointer -ffunction-sections -fdata-sections)
# upstream's per-file flags
set_source_files_properties("${U}/plugins/gpu_neon/psx_gpu_if.c" PROPERTIES
  COMPILE_DEFINITIONS "NEON_BUILD;TEXTURE_CACHE_4BPP;TEXTURE_CACHE_8BPP;SIMD_BUILD")
set_source_files_properties("${U}/plugins/gpu_neon/psx_gpu/psx_gpu_simd.c" PROPERTIES COMPILE_DEFINITIONS "SIMD_BUILD")
# the "libretro" sound driver is the one that hands samples to the host; main.c then leaves SysPrintf to us
set_source_files_properties("${U}/plugins/dfsound/out.c" "${U}/frontend/main.c" PROPERTIES COMPILE_DEFINITIONS "HAVE_LIBRETRO")
# .chd: libchdr from upstream's deps/ (bundled lzma and zstd, the NDK's zlib), linked statically
set(BUILD_SHARED_LIBS OFF)
set(WITH_SYSTEM_ZLIB ON)
add_subdirectory("${U}/deps/libchdr" "${CMAKE_BINARY_DIR}/chdr" EXCLUDE_FROM_ALL)
set_source_files_properties("${U}/libpcsxcore/cdriso.c" PROPERTIES COMPILE_DEFINITIONS "HAVE_CHD")
target_include_directories(hive_pcsx_rearmed PRIVATE "${U}/deps/libchdr/include")
target_link_libraries(hive_pcsx_rearmed PRIVATE chdr-static m z)
target_link_options(hive_pcsx_rearmed PRIVATE -Wl,--exclude-libs,ALL -Wl,--gc-sections -Wl,-z,max-page-size=16384)

add_executable(smoke_psx tests/smoke_psx.c)
target_include_directories(smoke_psx PRIVATE "${HIVE_ABI_INCLUDE}")
target_link_libraries(smoke_psx PRIVATE ${CMAKE_DL_LIBS})
