cmake_minimum_required(VERSION 3.20)
set(HIVE_CELL_VERSION "2.6.0+hive.0" CACHE STRING "cell version, must equal manifest.version")
project(hive_mupen64plus C CXX ASM)
find_package(Python3 REQUIRED COMPONENTS Interpreter)

if(NOT ANDROID OR NOT ANDROID_ABI STREQUAL "arm64-v8a")
  message(FATAL_ERROR "this cell is only built for Android arm64-v8a (the core's ARM64 dynarec)")
endif()

set(HIVE_ABI_INCLUDE "${CMAKE_CURRENT_SOURCE_DIR}/../../../hive-abi/include" CACHE PATH "hive-abi include dir")
set(HIVE_N64_GFX "gliden64" CACHE STRING "video plugin: gliden64 (the cell) or dummy (no picture, for the smoke test)")
set(CORE "${CMAKE_CURRENT_SOURCE_DIR}/core")
set(RSP "${CMAKE_CURRENT_SOURCE_DIR}/rsp-hle")
set(SRC "${CORE}/src")
set(SUB "${CORE}/subprojects")

# ---- mupen64plus-core: the same file list as projects/unix/Makefile, minus what needs SDL windows,
# events, libpng or a dlopen of plugins (replaced by src/core_stubs.c and src/hive_plugins.c) ----
set(CORE_SOURCES
  api/callbacks.c api/common.c api/config.c api/debugger.c api/frontend.c
  backends/api/video_capture_backend.c backends/plugins_compat/audio_plugin_compat.c
  backends/plugins_compat/input_plugin_compat.c backends/clock_ctime_plus_delta.c
  backends/dummy_video_capture.c backends/file_storage.c
  device/cart/cart.c device/cart/af_rtc.c device/cart/cart_rom.c device/cart/eeprom.c
  device/cart/flashram.c device/cart/is_viewer.c device/cart/sram.c
  device/controllers/game_controller.c device/controllers/vru_controller.c
  device/controllers/paks/biopak.c device/controllers/paks/mempak.c
  device/controllers/paks/rumblepak.c device/controllers/paks/transferpak.c
  device/dd/dd_controller.c device/dd/disk.c device/device.c
  device/gb/gb_cart.c device/gb/mbc3_rtc.c device/gb/m64282fp.c device/memory/memory.c
  device/pif/bootrom_hle.c device/pif/cic.c device/pif/n64_cic_nus_6105.c device/pif/pif.c
  device/r4300/cached_interp.c device/r4300/cp0.c device/r4300/cp1.c device/r4300/cp2.c
  device/r4300/idec.c device/r4300/interrupt.c device/r4300/pure_interp.c
  device/r4300/r4300_core.c device/r4300/tlb.c
  device/rcp/ai/ai_controller.c device/rcp/mi/mi_controller.c device/rcp/pi/pi_controller.c
  device/rcp/rdp/fb.c device/rcp/rdp/rdp_core.c device/rcp/ri/ri_controller.c
  device/rcp/rsp/rsp_core.c device/rcp/si/si_controller.c device/rcp/vi/vi_controller.c
  device/rdram/rdram.c
  main/main.c main/util.c main/cheat.c main/rom.c main/savestates.c main/workqueue.c
  plugin/plugin.c plugin/dummy_video.c plugin/dummy_audio.c plugin/dummy_input.c plugin/dummy_rsp.c
  osal/files_unix.c
  # ARM64 dynamic recompiler (what makes N64 playable on a phone)
  device/r4300/new_dynarec/new_dynarec.c device/r4300/new_dynarec/arm64/linkage_arm64.S)
list(TRANSFORM CORE_SOURCES PREPEND "${SRC}/")
list(APPEND CORE_SOURCES
  ${SUB}/minizip/ioapi.c ${SUB}/minizip/unzip.c ${SUB}/minizip/zip.c ${SUB}/md5/md5.c)

# ---- rsp-hle: renamed so it does not clash with our own audio/input plugins ----
file(GLOB RSP_SOURCES "${RSP}/src/*.c")
list(FILTER RSP_SOURCES EXCLUDE REGEX "osal_dynamiclib_")
set(RSP_RENAMES PluginStartup PluginShutdown PluginGetVersion DoRspCycles InitiateRSP RomClosed)
set(RSP_DEFS "")
foreach(n ${RSP_RENAMES})
  list(APPEND RSP_DEFS "${n}=rsp_${n}")
endforeach()

# The arm64 assembly shares struct offsets with C through asm_defines_gas.h, which is generated
# from the object file of asm_defines.c (same trick as the upstream Makefile, in Python).
set(GEN "${CMAKE_CURRENT_BINARY_DIR}/asm_gen")
set(CORE_INCLUDES ${CMAKE_CURRENT_SOURCE_DIR}/src/sdl_shim ${SRC} ${GEN} ${SUB}/minizip ${SUB}/md5 ${SUB}/xxhash)
set(CORE_DEFS NDEBUG M64P_PARALLEL DYNAREC NEW_DYNAREC=4 NOCRYPT NOUNCRYPT IOAPI_NO_64 _GNU_SOURCE)
set(CORE_OPTS -fno-strict-aliasing -fvisibility=hidden -fPIC -w -O2)

add_library(asm_defs_obj OBJECT ${SRC}/asm_defines/asm_defines.c)
target_include_directories(asm_defs_obj PRIVATE ${CORE_INCLUDES})
target_compile_definitions(asm_defs_obj PRIVATE ${CORE_DEFS})
target_compile_options(asm_defs_obj PRIVATE ${CORE_OPTS})
add_custom_command(OUTPUT ${GEN}/asm_defines_gas.h
  COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/gen_asm_defines.py ${GEN} $<TARGET_OBJECTS:asm_defs_obj>
  DEPENDS asm_defs_obj ${CMAKE_CURRENT_SOURCE_DIR}/gen_asm_defines.py VERBATIM)
add_custom_target(asm_gen DEPENDS ${GEN}/asm_defines_gas.h)

add_library(hive_core_objs OBJECT ${CORE_SOURCES})
add_dependencies(hive_core_objs asm_gen)
target_include_directories(hive_core_objs PRIVATE ${CORE_INCLUDES})
target_compile_definitions(hive_core_objs PRIVATE ${CORE_DEFS})
target_compile_options(hive_core_objs PRIVATE ${CORE_OPTS})
set_property(TARGET hive_core_objs PROPERTY C_STANDARD 11)

add_library(hive_rsp_objs OBJECT ${RSP_SOURCES})
target_include_directories(hive_rsp_objs PRIVATE ${RSP}/src ${SRC}/api)
target_compile_definitions(hive_rsp_objs PRIVATE ${RSP_DEFS})
target_compile_options(hive_rsp_objs PRIVATE -fno-strict-aliasing -fvisibility=hidden -fPIC -w -O2)

# ---- GLideN64 (video): the source list upstream builds for Android, minus the Qt UI, the texture
# enhancer (TxFilterStub), the OSD font (TextDrawerStub) and the Windows files. Its exported plugin
# functions are renamed gl_* so they do not clash with the core's own (PluginGetVersion, RomClosed...).
set(GL_OBJS "")
set(GL_DEFS "")
if(HIVE_N64_GFX STREQUAL "gliden64")
  set(GLN "${CMAKE_CURRENT_SOURCE_DIR}/gliden64")
  set(GLS "${GLN}/src")
  file(GLOB GL_TOP "${GLS}/*.cpp")
  list(FILTER GL_TOP EXCLUDE REGEX "/(3DMath|CRC32|CRC32_ARMV8|CRC_OPT|Log|RSP_LoadMatrix|RSP_LoadMatrixX86|TextDrawer|ZilmarPluginAPI|iob)\\.cpp$")
  file(GLOB_RECURSE GL_GFX "${GLS}/Graphics/*.cpp")
  list(FILTER GL_GFX EXCLUDE REGEX "/OpenGLContext/windows/")
  file(GLOB GL_DIRS "${GLS}/BufferCopy/*.cpp" "${GLS}/DepthBufferRender/*.cpp" "${GLS}/common/*.cpp"
       "${GLS}/uCodes/*.cpp" "${GLS}/Neon/*.cpp" "${GLS}/mupenplus/*.cpp")
  set(GL_SOURCES ${GL_TOP} ${GL_GFX} ${GL_DIRS} ${GLS}/osal/osal_files_unix.c ${GLS}/osal/osal_keys_linux.c)

  file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/gl_inc")
  file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/gl_inc/Revision.h" "#define PLUGIN_REVISION \"a04081a\"\n")
  set(GL_EXPORTS InitiateGFX MoveScreen ProcessDList ProcessRDPList RomClosed ShowCFB UpdateScreen ViStatusChanged
      ViWidthChanged ChangeWindow FBWrite FBRead FBGetFrameBufferInfo RomOpen PluginGetVersion PluginStartup
      PluginShutdown ReadScreen2 SetRenderingCallback ResizeVideoOutput)
  # also the names it defines for itself that the core defines too: its pointers to the core's Config*
  # API (same names as the functions they point to) and its own copy of the osal file helpers
  set(GL_CLASH ConfigGetSharedDataFilepath ConfigGetUserConfigPath ConfigGetUserDataPath ConfigGetUserCachePath
      ConfigOpenSection ConfigDeleteSection ConfigSaveSection ConfigSaveFile ConfigSetDefaultInt ConfigSetDefaultFloat
      ConfigSetDefaultBool ConfigSetDefaultString ConfigGetParamInt ConfigGetParamFloat ConfigGetParamBool
      ConfigGetParamString ConfigExternalGetParameter ConfigExternalOpen ConfigExternalClose
      osal_path_existsA osal_path_existsW osal_is_absolute_path osal_is_directory osal_mkdirp osal_search_dir_open
      osal_search_dir_read_next osal_search_dir_close osal_keys_init osal_keys_quit osal_keys_update_state osal_is_key_pressed)
  foreach(n ${GL_EXPORTS} ${GL_CLASH})
    list(APPEND GL_DEFS "${n}=gl_${n}")
  endforeach()
  list(APPEND GL_DEFS MUPENPLUSAPI TXFILTER_LIB OS_ANDROID EGL EGL_EGLEXT_PROTOTYPES __VEC4_OPT __NEON_OPT NDEBUG)

  add_library(hive_gl_objs OBJECT ${GL_SOURCES})
  target_include_directories(hive_gl_objs PRIVATE ${GLS} ${GLS}/inc ${GLS}/osal ${CMAKE_CURRENT_BINARY_DIR}/gl_inc)
  target_compile_definitions(hive_gl_objs PRIVATE ${GL_DEFS})
  target_compile_options(hive_gl_objs PRIVATE -fvisibility=hidden -fPIC -w -O2 -pthread)
  set_property(TARGET hive_gl_objs PROPERTY CXX_STANDARD 17)
  # GLideN64 looks the core's functions up with dlsym(core handle, name); here that handle is a table.
  set_source_files_properties(${GLS}/mupenplus/MupenPlusAPIImpl.cpp PROPERTIES COMPILE_DEFINITIONS "dlsym=osal_dynlib_getproc")
  set(GL_OBJS $<TARGET_OBJECTS:hive_gl_objs>)
endif()

add_library(hive_mupen64plus SHARED
  src/hive_mupen64plus.c src/hive_plugins.c src/hive_vidext.c src/hive_data.c src/core_stubs.c src/sdl_shim.c
  $<TARGET_OBJECTS:hive_core_objs> $<TARGET_OBJECTS:hive_rsp_objs> ${GL_OBJS})
target_include_directories(hive_mupen64plus PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/src/sdl_shim ${SRC} ${HIVE_ABI_INCLUDE})
# the .ini files are copied next to the build so the assembler gets a plain path (.incbin in src/hive_data.c)
set(DATA "${CMAKE_CURRENT_BINARY_DIR}/data")
configure_file("${CORE}/data/mupen64plus.ini" "${DATA}/mupen64plus.ini" COPYONLY)
set(DATA_FILES "${DATA}/mupen64plus.ini")
if(HIVE_N64_GFX STREQUAL "gliden64")
  configure_file("${CMAKE_CURRENT_SOURCE_DIR}/gliden64/ini/GLideN64.custom.ini" "${DATA}/GLideN64.custom.ini" COPYONLY)
  list(APPEND DATA_FILES "${DATA}/GLideN64.custom.ini")
endif()
set_source_files_properties(src/hive_data.c PROPERTIES OBJECT_DEPENDS "${DATA_FILES}" COMPILE_DEFINITIONS "HIVE_DATA_DIR=\"${DATA}\"")
target_compile_definitions(hive_mupen64plus PRIVATE HIVE_CELL_VERSION="${HIVE_CELL_VERSION}")
if(HIVE_N64_GFX STREQUAL "gliden64")
  target_compile_definitions(hive_mupen64plus PRIVATE HIVE_GLIDEN64)
endif()
set_target_properties(hive_mupen64plus PROPERTIES LINKER_LANGUAGE CXX)
target_compile_options(hive_mupen64plus PRIVATE -fvisibility=hidden -fPIC -Wno-unused-parameter)
target_link_libraries(hive_mupen64plus PRIVATE z log m android EGL GLESv3)
target_link_options(hive_mupen64plus PRIVATE
  -Wl,--version-script=${CMAKE_CURRENT_SOURCE_DIR}/exports.map -Wl,-z,max-page-size=16384)

add_executable(smoke_n64 tests/smoke_n64.c)
target_include_directories(smoke_n64 PRIVATE ${HIVE_ABI_INCLUDE})
target_link_libraries(smoke_n64 PRIVATE ${CMAKE_DL_LIBS})