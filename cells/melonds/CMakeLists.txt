cmake_minimum_required(VERSION 3.16)
project(hive_cell_melonds C CXX)

set(HIVE_CELL_VERSION "1.1.0+hive.0" CACHE STRING "upstream tag + hive revision")
set(HIVE_ABI_INCLUDE "${CMAKE_CURRENT_LIST_DIR}/../../../hive-abi/include" CACHE PATH "hive-abi/include")

# melonDS's core (upstream/src) builds as a library of its own; its Qt/SDL frontend is not built. The list mirrors
# upstream/src/CMakeLists.txt without the JIT, the OpenGL renderers and the GDB stub (shortcut: interpreter and
# software renderer only; upgrade by adding the ARMJIT_A64 sources and -DJIT_ENABLED once the memory mapping is tried on Android).
set(MELON "${CMAKE_CURRENT_LIST_DIR}/upstream/src")
file(GLOB CORE_SOURCES CONFIGURE_DEPENDS "${MELON}/*.cpp" "${MELON}/DSP_HLE/*.cpp" "${MELON}/NDSCart/*.cpp")
list(FILTER CORE_SOURCES EXCLUDE REGEX "ARMJIT|OpenGL|GPU3D_Compute")
set(C_SOURCES
    ${MELON}/fatfs/ff.c ${MELON}/fatfs/ffsystem.c ${MELON}/fatfs/ffunicode.c
    ${MELON}/sha1/sha1.c ${MELON}/tiny-AES-c/aes.c ${MELON}/xxhash/xxhash.c ${MELON}/blip-buf/blip_buf.c)

# version.h, as upstream's configure_file would write it
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/gen/version.h"
"#define MELONDS_URL \"https://melonds.kuribo64.net\"\n#define MELONDS_VERSION_BASE \"1.1\"\n#define MELONDS_VERSION_SUFFIX \"\"\n#define MELONDS_VERSION MELONDS_VERSION_BASE MELONDS_VERSION_SUFFIX\n")

set(BUILD_SHARED_LIBS OFF)
# teakra is a static library linked into a shared object: Linux refuses non-PIC objects there (Android defaults to PIC)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
add_subdirectory("${MELON}/teakra" "${CMAKE_CURRENT_BINARY_DIR}/teakra" EXCLUDE_FROM_ALL)

add_library(hive_melonds SHARED ${CORE_SOURCES} ${C_SOURCES} src/hive_melonds.cpp)
set_target_properties(hive_melonds PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_compile_definitions(hive_melonds PRIVATE HIVE_CELL_VERSION="${HIVE_CELL_VERSION}")
if(CMAKE_SYSTEM_PROCESSOR MATCHES "aarch64|arm64|ARM64")
  target_compile_definitions(hive_melonds PRIVATE ARCHITECTURE_ARM64=1)
else()
  target_compile_definitions(hive_melonds PRIVATE ARCHITECTURE_x86_64=1)
endif()
target_include_directories(hive_melonds PRIVATE "${MELON}" "${CMAKE_CURRENT_BINARY_DIR}/gen" "${HIVE_ABI_INCLUDE}")
target_link_libraries(hive_melonds PRIVATE teakra)
if(WIN32)
  target_compile_definitions(hive_melonds PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)  # windows.h's min/max macros break std::numeric_limits
endif()
if(NOT MSVC)
  target_compile_options(hive_melonds PRIVATE -fvisibility=hidden -fwrapv -w)
  target_link_options(hive_melonds PRIVATE -Wl,--exclude-libs,ALL)
endif()

# The smoke test for this cell (a synthetic DS ROM), same idea as the other cells'.
add_executable(smoke_nds tests/smoke_nds.c)
target_include_directories(smoke_nds PRIVATE "${HIVE_ABI_INCLUDE}")
if(UNIX)
  target_link_libraries(smoke_nds PRIVATE ${CMAKE_DL_LIBS})
endif()
if(NOT ANDROID AND NOT MSVC)
  enable_testing()
  file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/smoke)
  add_test(NAME smoke_nds COMMAND smoke_nds $<TARGET_FILE:hive_melonds> ${CMAKE_CURRENT_BINARY_DIR}/smoke)
endif()
