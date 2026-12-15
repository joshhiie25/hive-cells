cmake_minimum_required(VERSION 3.16)
project(hive_cell_nestopia C CXX)

set(HIVE_CELL_VERSION "2.0.0+hive.0" CACHE STRING "upstream tag + hive revision")
set(HIVE_ABI_INCLUDE "${CMAKE_CURRENT_LIST_DIR}/../../../hive-abi/include" CACHE PATH "hive-abi/include")

# Nestopia's core is a self-contained library (source/core); the frontends under source/ are not built.
set(CORE "${CMAKE_CURRENT_LIST_DIR}/upstream/source/core")
file(GLOB_RECURSE CORE_SOURCES CONFIGURE_DEPENDS "${CORE}/*.cpp")

add_library(hive_nestopia SHARED ${CORE_SOURCES} src/hive_nestopia.cc)
set_target_properties(hive_nestopia PROPERTIES CXX_STANDARD 14 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
# NO_ZLIB: no compressed states or archives. (The NST_NO_xBR/HQ/SCALEX switches break the build: their .cpp files are not guarded.)
target_compile_definitions(hive_nestopia PRIVATE HIVE_CELL_VERSION="${HIVE_CELL_VERSION}" NST_NO_ZLIB)
target_include_directories(hive_nestopia PRIVATE "${CORE}" "${HIVE_ABI_INCLUDE}")
if(NOT MSVC)
  target_compile_options(hive_nestopia PRIVATE -fvisibility=hidden -fno-strict-aliasing -w -Wno-c++11-narrowing)  # clang makes narrowing in Nestopia's HqX tables an error
  target_link_options(hive_nestopia PRIVATE -Wl,--exclude-libs,ALL)
endif()

# Same smoke host as the other cells: it only talks hive-abi.
add_executable(smoke_host ../mgba/tests/smoke_host.c)
target_include_directories(smoke_host PRIVATE "${HIVE_ABI_INCLUDE}")
if(UNIX)
  target_link_libraries(smoke_host PRIVATE ${CMAKE_DL_LIBS})
endif()
if(NOT ANDROID)
  enable_testing()
  file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/smoke_nes)
  add_test(NAME smoke_nes COMMAND smoke_host $<TARGET_FILE:hive_nestopia> ${CMAKE_CURRENT_BINARY_DIR}/smoke_nes nestopia nes)
endif()
