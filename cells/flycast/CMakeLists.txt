cmake_minimum_required(VERSION 3.22.1)
set(HIVE_CELL_VERSION "2.7.0+hive.0" CACHE STRING "upstream tag + hive revision")
project(hive_cell_flycast C CXX ASM)

set(HIVE_ABI_INCLUDE "${CMAKE_CURRENT_LIST_DIR}/../../../hive-abi/include" CACHE PATH "hive-abi/include")
set(UP "${CMAKE_CURRENT_LIST_DIR}/upstream")

# Flycast's own CMake builds `flycast` (the Android library) from ~4000 files across a dozen CMakeLists. Rather than copy that
# list, this cell builds that project as is and swaps only what is the *app*: the JNI shell (Android.cpp, Java input/audio glue)
# is not compiled; src/hive_flycast.cpp provides what the shell provided. The knobs below are what its Gradle build passes plus
# the features Hive does not need (Vulkan, Lua scripting, crash upload).
set(USE_VULKAN OFF CACHE BOOL "" FORCE)
set(USE_GLES ON CACHE BOOL "" FORCE)
set(USE_BREAKPAD OFF CACHE BOOL "" FORCE)
set(USE_LUA OFF CACHE BOOL "" FORCE)
set(USE_DISCORD OFF CACHE BOOL "" FORCE)
set(USE_OPENMP OFF CACHE BOOL "" FORCE)
set(ENABLE_CTEST OFF CACHE BOOL "" FORCE)
set(CMAKE_BUILD_TYPE Release CACHE STRING "" FORCE)

# Swappy (Google's frame pacing, needs Java) is replaced by a stub library; the SWAPPY define is dropped so core/wsi/egl.cpp
# creates the plain EGL context itself.
file(WRITE "${CMAKE_BINARY_DIR}/swappy_stub.c" "int hive_swappy_stub;\n")
add_library(swappy_static STATIC "${CMAKE_BINARY_DIR}/swappy_stub.c")

macro(add_subdirectory dir)
  if("${dir}" MATCHES "android-studio|games-frame-pacing")
    # skipped on purpose, see above
  else()
    _add_subdirectory(${ARGV})
  endif()
endmacro()
function(target_compile_definitions)
  set(args ${ARGV})
  list(REMOVE_ITEM args SWAPPY)
  _target_compile_definitions(${args})
endfunction()

add_subdirectory("${UP}" flycast_build)

set_target_properties(flycast PROPERTIES OUTPUT_NAME hive_flycast)
target_sources(flycast PRIVATE "${CMAKE_CURRENT_LIST_DIR}/src/hive_flycast.cpp")
target_include_directories(flycast PRIVATE "${HIVE_ABI_INCLUDE}"
  # headers of the skipped shell that core files still include (i18n.h -> android_locale.h, ...); their .cpp are replaced by the host
  "${UP}/shell/android-studio/flycast/src/main/jni/src")
target_compile_definitions(flycast PRIVATE HIVE_CELL_VERSION="${HIVE_CELL_VERSION}")
target_link_options(flycast PRIVATE -Wl,--exclude-libs,ALL -Wl,--gc-sections -Wl,-z,max-page-size=16384)

# build_android.py builds the target named after the artifact.
add_custom_target(hive_flycast DEPENDS flycast)

add_executable(smoke_host ../mgba/tests/smoke_host.c)
target_include_directories(smoke_host PRIVATE "${HIVE_ABI_INCLUDE}")
target_link_libraries(smoke_host PRIVATE dl)
