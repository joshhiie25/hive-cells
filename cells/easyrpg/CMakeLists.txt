cmake_minimum_required(VERSION 3.22)
project(hive_cell_easyrpg C CXX)

# EasyRPG Player (upstream/) plus its libraries, built from the pinned submodules by tools/build_deps.py into EASYRPG_DEPS.
# The Player's own CMake is not used: it has no "embedded host" platform. Its source list is read from it, so a bump of the
# submodule follows by itself, and the only Hive code is src/ (the Player's platform layer written for hive-abi).
set(HIVE_CELL_VERSION "0.8.1+hive.0" CACHE STRING "version string the cell reports (semver: upstream 0.8.1.1 has four parts, the schema takes three)")
set(EASYRPG_DEPS "" CACHE PATH "install prefix written by tools/build_deps.py")
if(NOT EASYRPG_DEPS)
    message(FATAL_ERROR "set -DEASYRPG_DEPS=<prefix> (run tools/build_deps.py first)")
endif()

set(UP "${CMAKE_CURRENT_SOURCE_DIR}/upstream")
set(HIVE_ABI_INCLUDE "${CMAKE_CURRENT_SOURCE_DIR}/../../../hive-abi/include" CACHE PATH "hive-abi headers")

file(READ "${UP}/CMakeLists.txt" PLAYER_CMAKE)
string(REGEX MATCHALL "src/[A-Za-z0-9_/]+\\.cpp" PLAYER_SRC "${PLAYER_CMAKE}")
list(REMOVE_DUPLICATES PLAYER_SRC)
# other platforms' code, the desktop button map (src/hive_input_buttons.cpp replaces it) and the executable's main()
list(FILTER PLAYER_SRC EXCLUDE REGEX "^src/platform/|^src/main\\.cpp$|input_buttons_desktop")
list(TRANSFORM PLAYER_SRC PREPEND "${UP}/")
list(LENGTH PLAYER_SRC NSRC)
if(NSRC LESS 150)
    message(FATAL_ERROR "found only ${NSRC} Player sources in ${UP}/CMakeLists.txt")
endif()

add_library(hive_easyrpg SHARED src/hive_easyrpg.cpp src/hive_input_buttons.cpp ${PLAYER_SRC})
set_target_properties(hive_easyrpg PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_include_directories(hive_easyrpg PRIVATE "${HIVE_ABI_INCLUDE}" "${UP}/src" "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${EASYRPG_DEPS}/include" "${EASYRPG_DEPS}/include/freetype2" "${EASYRPG_DEPS}/include/pixman-1")

# what the Player's CMake sets for its libraries: freetype text, ogg vorbis, the built-in MIDI synthesiser and WAV decoder
target_compile_definitions(hive_easyrpg PRIVATE PLAYER_UI=HiveUi SUPPORT_AUDIO=1 HAVE_FREETYPE WANT_FMMIDI=1 WANT_DRWAV=1
    HAVE_OGGVORBIS "HIVE_CELL_VERSION=\"${HIVE_CELL_VERSION}\"")
set_source_files_properties("${UP}/src/version.cpp" PROPERTIES COMPILE_DEFINITIONS
    "EP_VERSION=\"0.8.1.1\";EP_VERSION_MAJOR=0;EP_VERSION_MINOR=8;EP_VERSION_PATCH=1;EP_VERSION_TWEAK=1;EP_VERSION_APPEND=\"\";EP_VERSION_GIT=\"\"")
# these two only use __ANDROID__ for APK/SAF (JNI + SDL) paths this cell does not have
set_source_files_properties("${UP}/src/filesystem_root.cpp" "${UP}/src/filefinder_rtp.cpp" PROPERTIES COMPILE_OPTIONS "-U__ANDROID__")
target_compile_options(hive_easyrpg PRIVATE -O2 -fPIC -Wno-deprecated-declarations
    "$<$<COMPILE_LANGUAGE:CXX>:SHELL:-include ${CMAKE_CURRENT_SOURCE_DIR}/src/hive_ui.h>")

set(LIBS lcf inih expat fmt pixman-1 freetype png16 vorbisfile vorbis ogg)
list(TRANSFORM LIBS PREPEND "${EASYRPG_DEPS}/lib/lib")
list(TRANSFORM LIBS APPEND ".a")
target_link_libraries(hive_easyrpg PRIVATE ${LIBS} -lz -llog -lm)
target_link_options(hive_easyrpg PRIVATE -static-libstdc++ -Wl,--gc-sections -Wl,-z,max-page-size=16384
    "-Wl,--version-script=${CMAKE_CURRENT_SOURCE_DIR}/exports.map")
