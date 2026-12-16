cmake_minimum_required(VERSION 3.16)
project(hive_cell_mgba_libretro C)

# mGBA's own libretro core, built from the mGBA checkout pinned in ./upstream. Hive loads it through its
# libretro host (hive-core/app/src/main/cpp/libretro_host.c); this cell has no adapter code of its own.
set(HIVE_CELL_VERSION "0.10.5+hive.1" CACHE STRING "upstream tag + hive revision (informational: the core does not read it)")

foreach(opt BUILD_QT BUILD_SDL BUILD_GL BUILD_GLES2 BUILD_GLES3 BUILD_SHARED BUILD_STATIC BUILD_LTO
        USE_DEBUGGERS USE_EDITLINE USE_GDB_STUB USE_FFMPEG USE_ZLIB USE_MINIZIP USE_PNG
        USE_LIBZIP USE_SQLITE3 USE_ELF USE_LUA USE_LZMA USE_DISCORD_RPC ENABLE_SCRIPTING)
  set(${opt} OFF CACHE BOOL "" FORCE)
endforeach()
set(BUILD_LIBRETRO ON CACHE BOOL "" FORCE)
set(SKIP_LIBRARY ON CACHE BOOL "" FORCE)
set(USE_EPOXY OFF CACHE STRING "" FORCE)
set(CMAKE_POLICY_VERSION_MINIMUM 3.5)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
# build_android.py looks for the library in the build directory itself
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR})
add_subdirectory(${CMAKE_CURRENT_LIST_DIR}/upstream mgba)
