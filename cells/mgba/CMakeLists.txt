cmake_minimum_required(VERSION 3.16)
project(hive_cell_mgba C)

set(HIVE_CELL_VERSION "0.10.5+hive.1" CACHE STRING "upstream tag + hive revision")
set(HIVE_ABI_INCLUDE "${CMAKE_CURRENT_LIST_DIR}/../../../hive-abi/include" CACHE PATH "hive-abi/include")

# mGBA as a library only: no frontends, no optional dependencies.
foreach(opt BUILD_QT BUILD_SDL BUILD_GL BUILD_GLES2 BUILD_GLES3 BUILD_SHARED BUILD_LTO
        USE_DEBUGGERS USE_EDITLINE USE_GDB_STUB USE_FFMPEG USE_ZLIB USE_MINIZIP USE_PNG
        USE_LIBZIP USE_SQLITE3 USE_ELF USE_LUA USE_LZMA USE_DISCORD_RPC ENABLE_SCRIPTING)
  set(${opt} OFF CACHE BOOL "" FORCE)
endforeach()
set(BUILD_STATIC ON CACHE BOOL "" FORCE)
set(USE_EPOXY OFF CACHE STRING "" FORCE)
# mGBA 0.10.5 declares cmake_minimum_required 2.8; CMake 4 refuses that without this.
set(CMAKE_POLICY_VERSION_MINIMUM 3.5)
# the static libmgba ends up inside a shared object; Linux refuses non-PIC objects there (Android defaults to PIC, so only the CI host build hit this)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
add_subdirectory(upstream EXCLUDE_FROM_ALL)

# struct mCore changes layout with these macros, so the cell must see the same ones.
get_directory_property(MGBA_DEFS DIRECTORY upstream COMPILE_DEFINITIONS)

add_library(hive_mgba SHARED src/hive_mgba.c)
option(HIVE_TEST_CRASH "test-only: build a cell that crashes on its first frame" OFF)
target_compile_definitions(hive_mgba PRIVATE HIVE_CELL_VERSION="${HIVE_CELL_VERSION}" ${MGBA_DEFS})
if(HIVE_TEST_CRASH)
    target_compile_definitions(hive_mgba PRIVATE HIVE_TEST_CRASH)
endif()
target_include_directories(hive_mgba PRIVATE
  ${HIVE_ABI_INCLUDE}
  ${CMAKE_CURRENT_LIST_DIR}/upstream/include
  ${CMAKE_CURRENT_BINARY_DIR}/upstream/include)
target_link_libraries(hive_mgba PRIVATE mgba)
if(NOT MSVC)
  target_compile_options(hive_mgba PRIVATE -fvisibility=hidden)
  target_link_options(hive_mgba PRIVATE -Wl,--exclude-libs,ALL)
endif()

# Smoke test host. On Android it is pushed to a device by hand (adb), so no add_test there.
add_executable(smoke_host tests/smoke_host.c)
target_include_directories(smoke_host PRIVATE ${HIVE_ABI_INCLUDE})
if(UNIX)
  target_link_libraries(smoke_host PRIVATE ${CMAKE_DL_LIBS})
endif()
if(NOT ANDROID)
  enable_testing()
  file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/smoke)
  add_test(NAME smoke COMMAND smoke_host $<TARGET_FILE:hive_mgba> ${CMAKE_CURRENT_BINARY_DIR}/smoke)
  foreach(sys gb gbc)
    file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/smoke_${sys})
    add_test(NAME smoke_${sys} COMMAND smoke_host $<TARGET_FILE:hive_mgba> ${CMAKE_CURRENT_BINARY_DIR}/smoke_${sys} mgba ${sys})
  endforeach()
endif()
