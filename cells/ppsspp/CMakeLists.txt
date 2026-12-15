cmake_minimum_required(VERSION 3.16)
project(hive_cell_ppsspp C CXX)

set(HIVE_CELL_VERSION "2.0.0+hive.0" CACHE STRING "upstream tag + hive revision")
set(HIVE_ABI_INCLUDE "${CMAKE_CURRENT_LIST_DIR}/../../../hive-abi/include" CACHE PATH "hive-abi/include")
set(HIVE_PYTHON "" CACHE FILEPATH "python used to pack the assets (default: python3 on PATH)")

set(UP "${CMAKE_CURRENT_LIST_DIR}/upstream")
if(UP MATCHES " ")
  message(FATAL_ERROR "ppsspp: GNU make reads PPSSPP's source list and cannot handle spaces in ${UP}; build from a path without spaces (junction or symlink).")
endif()

# --- What to compile: exactly what PPSSPP's own libretro build compiles, read with the NDK's GNU make -------------------
# (Makefile.common is the one place that knows the ~890 sources and the include paths; reading it keeps the cell in step
# with the pin.) Only the libretro *frontend* files are dropped: src/hive_ppsspp.cpp replaces them.
find_program(HIVE_MAKE NAMES make gmake mingw32-make
  HINTS "${CMAKE_ANDROID_NDK}/prebuilt/windows-x86_64/bin" "${CMAKE_ANDROID_NDK}/prebuilt/linux-x86_64/bin" "${CMAKE_ANDROID_NDK}/prebuilt/darwin-x86_64/bin"
  NO_CMAKE_FIND_ROOT_PATH)
if(NOT HIVE_MAKE)
  message(FATAL_ERROR "ppsspp: GNU make not found")
endif()
set(GIT_VERSION_SRC "${CMAKE_BINARY_DIR}/git-version.cpp")
file(WRITE "${GIT_VERSION_SRC}" "const char *PPSSPP_GIT_VERSION = \"v2.0\";\n#define PPSSPP_GIT_VERSION_NO_UPDATE 1\n")
file(WRITE "${CMAKE_BINARY_DIR}/sources.mk" "
CORE_DIR := ${UP}
platform := android
PLATFORM_EXT := android
TARGET_ARCH := arm64
WITH_DYNAREC := 1
HAVE_NEON := 1
GLES := 1
include $(CORE_DIR)/libretro/Makefile.common
include $(CORE_DIR)/ext/ffmpeg-build/sources.mk
print: ; @:
$(foreach f,$(SOURCES_CXX) $(SOURCES_C),$(info SRC $(f)))
$(foreach f,$(FFMPEG_SOURCES),$(info FFSRC $(f)))
$(info INC $(INCFLAGS))
$(info FLAGS $(COREFLAGS))
")
execute_process(COMMAND "${HIVE_MAKE}" -f "${CMAKE_BINARY_DIR}/sources.mk" "GIT_VERSION_SRC=${GIT_VERSION_SRC}" GIT_VERSION_NO_UPDATE=1 HAVE_LIBRETRO_VFS=0 print
  OUTPUT_VARIABLE MK_OUT ERROR_VARIABLE MK_ERR RESULT_VARIABLE MK_RC)
if(NOT MK_RC EQUAL 0)
  message(FATAL_ERROR "ppsspp: reading Makefile.common failed (${MK_RC}): ${MK_ERR}")
endif()
string(REPLACE "\r" "" MK_OUT "${MK_OUT}")
string(REPLACE "\n" ";" MK_LINES "${MK_OUT}")
set(PPSSPP_SOURCES)
set(FFMPEG_SOURCES)
foreach(l IN LISTS MK_LINES)
  if(l MATCHES "^SRC (.+)$")
    set(f "${CMAKE_MATCH_1}")
    if(NOT f MATCHES "/libretro/[^/]+\\.cpp$")   # libretro.cpp, LibretroGLContext.cpp, ... (the frontend)
      list(APPEND PPSSPP_SOURCES "${f}")
    endif()
  elseif(l MATCHES "^FFSRC (.+)$")
    list(APPEND FFMPEG_SOURCES "${UP}/ext/ffmpeg/${CMAKE_MATCH_1}")
  elseif(l MATCHES "^INC (.*)$")
    set(PPSSPP_INC "${CMAKE_MATCH_1}")
  elseif(l MATCHES "^FLAGS (.*)$")
    set(PPSSPP_MKFLAGS "${CMAKE_MATCH_1}")
  endif()
endforeach()
list(LENGTH PPSSPP_SOURCES N_SRC)
list(LENGTH FFMPEG_SOURCES N_FF)
message(STATUS "ppsspp: ${N_SRC} sources, ${N_FF} ffmpeg sources")
if(N_SRC LESS 500 OR N_FF LESS 100)
  message(FATAL_ERROR "ppsspp: the source list looks wrong (${N_SRC}/${N_FF})")
endif()
separate_arguments(PPSSPP_INC_LIST NATIVE_COMMAND "${PPSSPP_INC}")
separate_arguments(PPSSPP_MKFLAGS_LIST NATIVE_COMMAND "${PPSSPP_MKFLAGS}")

# --- FFmpeg 3.0.2 (vendored, LGPL): static ---------------------------------------------------------------------------------
add_library(hive_ffmpeg STATIC ${FFMPEG_SOURCES})
target_include_directories(hive_ffmpeg PRIVATE "${UP}/ext/ffmpeg-build" "${UP}/ext/ffmpeg")
target_compile_definitions(hive_ffmpeg PRIVATE HAVE_AV_CONFIG_H _ISOC99_SOURCE _FILE_OFFSET_BITS=64 _LARGEFILE_SOURCE)
target_compile_options(hive_ffmpeg PRIVATE -O2 -w -Werror=implicit-function-declaration -fPIC)

# --- The embedded runtime assets ---------------------------------------------------------------------------------------------
set(ASSETS_BIN "${CMAKE_BINARY_DIR}/ppsspp-assets.bin")
if(HIVE_PYTHON)
  set(PY "${HIVE_PYTHON}")
else()
  find_program(PY NAMES python3 python NO_CMAKE_FIND_ROOT_PATH)
endif()
if(NOT PY)
  message(FATAL_ERROR "ppsspp: python not found (set -DHIVE_PYTHON=...)")
endif()
add_custom_command(OUTPUT "${ASSETS_BIN}"
  COMMAND "${PY}" -I "${CMAKE_CURRENT_LIST_DIR}/tools/gen_assets.py" "${UP}/assets" "${ASSETS_BIN}"
  DEPENDS "${CMAKE_CURRENT_LIST_DIR}/tools/gen_assets.py" VERBATIM)
add_custom_target(hive_ppsspp_assets DEPENDS "${ASSETS_BIN}")

# --- The cell ------------------------------------------------------------------------------------------------------------------
add_library(hive_ppsspp SHARED ${PPSSPP_SOURCES} "${GIT_VERSION_SRC}" src/hive_ppsspp.cpp)
add_dependencies(hive_ppsspp hive_ppsspp_assets)
set_target_properties(hive_ppsspp PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS ON)
# The same definitions PPSSPP's libretro/jni/Android.mk uses for Android arm64 + GLES, plus what Makefile.common adds itself.
target_compile_definitions(hive_ppsspp PRIVATE
  HIVE_CELL_VERSION="${HIVE_CELL_VERSION}" HIVE_ASSETS_BIN="${ASSETS_BIN}"
  _ARCH_64 INLINE=inline PPSSPP USE_FFMPEG WITH_UPNP MOBILE_DEVICE BAKE_IN_GIT DYNAREC __LIBRETRO__ USING_GLES2
  PNG_ARM_NEON_OPT=0 __STDC_CONSTANT_MACROS GLEW_NO_GLU MINIUPNP_STATICLIB SPIRV_CROSS_EXCEPTIONS_TO_ASSERTIONS ANDROID)
target_compile_options(hive_ppsspp PRIVATE ${PPSSPP_MKFLAGS_LIST} ${PPSSPP_INC_LIST} "-I${HIVE_ABI_INCLUDE}"
  -O2 -w -fvisibility=hidden -fPIC -ffunction-sections -fdata-sections)
target_link_libraries(hive_ppsspp PRIVATE hive_ffmpeg EGL GLESv3 android log dl atomic m)
target_link_options(hive_ppsspp PRIVATE -Wl,--exclude-libs,ALL -Wl,--gc-sections -Wl,-z,max-page-size=16384)

# Same smoke host as the other cells: it only talks hive-abi. Software-only checks (no window): load + a few frames.
add_executable(smoke_host ../mgba/tests/smoke_host.c)
target_include_directories(smoke_host PRIVATE "${HIVE_ABI_INCLUDE}")
target_link_libraries(smoke_host PRIVATE ${CMAKE_DL_LIBS})