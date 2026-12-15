cmake_minimum_required(VERSION 3.16)
project(hive_cell_sameboy C)

set(HIVE_CELL_VERSION "1.0.5+hive.0" CACHE STRING "upstream tag + hive revision")
set(HIVE_ABI_INCLUDE "${CMAKE_CURRENT_LIST_DIR}/../../../hive-abi/include" CACHE PATH "hive-abi/include")

# SameBoy's emulation core is the plain-C files under Core/ (the libretro build lists the same ones); the debugger,
# cheats and rewind are off like there. Time keeping stays on so the RTC of Pokemon Gold/Silver follows real time.
set(SB "${CMAKE_CURRENT_LIST_DIR}/upstream")
set(CORE_SOURCES ${SB}/Core/gb.c ${SB}/Core/sgb.c ${SB}/Core/apu.c ${SB}/Core/memory.c ${SB}/Core/mbc.c ${SB}/Core/timing.c
    ${SB}/Core/display.c ${SB}/Core/camera.c ${SB}/Core/sm83_cpu.c ${SB}/Core/joypad.c ${SB}/Core/save_state.c
    ${SB}/Core/random.c ${SB}/Core/rumble.c)

file(STRINGS "${SB}/version.mk" SB_VERSION_LINE REGEX "^VERSION")
string(REGEX REPLACE "^VERSION[ :=]*" "" SB_VERSION "${SB_VERSION_LINE}")
file(STRINGS "${SB}/LICENSE" SB_COPYRIGHT_LINE REGEX "Copyright \\(c\\)" LIMIT_COUNT 1)
string(REGEX MATCH "20[2-9][0-9]" SB_YEAR "${SB_COPYRIGHT_LINE}")

add_library(hive_sameboy SHARED ${CORE_SOURCES} src/hive_sameboy.c src/boot_roms.c)
set_target_properties(hive_sameboy PROPERTIES C_STANDARD 11 C_EXTENSIONS ON)
target_compile_definitions(hive_sameboy PRIVATE HIVE_CELL_VERSION="${HIVE_CELL_VERSION}" GB_VERSION="${SB_VERSION}"
    GB_COPYRIGHT_YEAR="${SB_YEAR}" _GNU_SOURCE _USE_MATH_DEFINES GB_DISABLE_REWIND GB_DISABLE_DEBUGGER GB_DISABLE_CHEATS)
# GB_INTERNAL gives the Core files their private view of the structs; only they get it.
set_source_files_properties(${CORE_SOURCES} PROPERTIES COMPILE_DEFINITIONS GB_INTERNAL)
target_include_directories(hive_sameboy PRIVATE "${SB}" "${HIVE_ABI_INCLUDE}")
if(NOT MSVC)
  target_compile_options(hive_sameboy PRIVATE -fvisibility=hidden -w -O2)
  target_link_options(hive_sameboy PRIVATE -Wl,--exclude-libs,ALL -Wl,-z,max-page-size=16384)
  target_link_libraries(hive_sameboy PRIVATE m)
endif()

# Same smoke host as the other cells: it only talks hive-abi.
add_executable(smoke_host ../mgba/tests/smoke_host.c)
target_include_directories(smoke_host PRIVATE "${HIVE_ABI_INCLUDE}")
if(UNIX)
  target_link_libraries(smoke_host PRIVATE ${CMAKE_DL_LIBS})
endif()
if(NOT ANDROID)
  enable_testing()
  foreach(sys gb gbc)
    file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/smoke_${sys})
    add_test(NAME smoke_${sys} COMMAND smoke_host $<TARGET_FILE:hive_sameboy> ${CMAKE_CURRENT_BINARY_DIR}/smoke_${sys} sameboy ${sys})
  endforeach()
endif()