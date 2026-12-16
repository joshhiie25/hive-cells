cmake_minimum_required(VERSION 3.16)
project(hive_cell_bsnes C CXX)

set(HIVE_CELL_VERSION "115.0.0+hive.0" CACHE STRING "upstream tag + hive revision")
set(HIVE_ABI_INCLUDE "${CMAKE_CURRENT_LIST_DIR}/../../../hive-abi/include" CACHE PATH "hive-abi/include")

# bsnes builds as a handful of unity translation units (each .cpp pulls in a whole module); this lists the
# same ones as its GNUmakefile (sfc + the three processors its makefile lists + the SameBoy core used for Super Game
# Boy; the other processors (gsu, hg51b, upd96050, sm83) are included by the sfc units or unused), minus the
# frontends, the filters, lzma and OpenMP. UP is the repo root, BS the bsnes/ folder inside it.
set(UP "${CMAKE_CURRENT_LIST_DIR}/upstream")
set(BS "${UP}/bsnes")
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

set(CXX_UNITS
  ${BS}/emulator/emulator.cpp
  ${BS}/sfc/interface/interface.cpp ${BS}/sfc/system/system.cpp ${BS}/sfc/controller/controller.cpp
  ${BS}/sfc/cartridge/cartridge.cpp ${BS}/sfc/memory/memory.cpp ${BS}/sfc/cpu/cpu.cpp ${BS}/sfc/smp/smp.cpp
  ${BS}/sfc/dsp/dsp.cpp ${BS}/sfc/ppu/ppu.cpp ${BS}/sfc/ppu-fast/ppu.cpp ${BS}/sfc/expansion/expansion.cpp
  ${BS}/sfc/coprocessor/coprocessor.cpp ${BS}/sfc/slot/slot.cpp
  ${BS}/processor/arm7tdmi/arm7tdmi.cpp ${BS}/processor/spc700/spc700.cpp ${BS}/processor/wdc65816/wdc65816.cpp
  src/hive_bsnes.cc)

set(GB_UNITS apu camera display gb joypad mbc memory printer random rewind save_state sgb sm83_cpu symbol_hash timing)
set(C_UNITS ${UP}/libco/libco.c)
foreach(u ${GB_UNITS})
  list(APPEND C_UNITS ${BS}/gb/Core/${u}.c)
endforeach()

add_library(bsnes_c OBJECT ${C_UNITS})
set_target_properties(bsnes_c PROPERTIES C_STANDARD 11)
target_compile_definitions(bsnes_c PRIVATE GB_INTERNAL DISABLE_DEBUGGER _GNU_SOURCE)
target_include_directories(bsnes_c PRIVATE ${BS} ${UP})

add_library(hive_bsnes SHARED ${CXX_UNITS} $<TARGET_OBJECTS:bsnes_c>)
set_target_properties(hive_bsnes PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_compile_definitions(hive_bsnes PRIVATE HIVE_CELL_VERSION="${HIVE_CELL_VERSION}" BUILD_PERFORMANCE)
# resources.hpp (the IPL ROM and the board database) lives in the libretro target; it is only data.
target_include_directories(hive_bsnes PRIVATE ${BS} ${UP} ${BS}/target-libretro "${HIVE_ABI_INCLUDE}")
if(NOT MSVC)
  if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
    target_compile_options(hive_bsnes PRIVATE -include stdexcept) # nall uses std::runtime_error without including it; clang gets it transitively, GCC does not
  endif()
  target_compile_options(hive_bsnes PRIVATE -fvisibility=hidden -fno-strict-aliasing -fwrapv -w -Wno-narrowing -Wno-multichar)
  target_compile_options(bsnes_c PRIVATE -fvisibility=hidden -w -Wno-multichar)
  target_link_options(hive_bsnes PRIVATE -Wl,--exclude-libs,ALL)
endif()

# Same smoke host as the other cells: it only talks hive-abi.
add_executable(smoke_host ../mgba/tests/smoke_host.c)
target_include_directories(smoke_host PRIVATE "${HIVE_ABI_INCLUDE}")
if(UNIX)
  target_link_libraries(smoke_host PRIVATE ${CMAKE_DL_LIBS})
endif()
if(NOT ANDROID AND NOT MSVC)
  enable_testing()
  file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/smoke_snes)
  add_test(NAME smoke_snes COMMAND smoke_host $<TARGET_FILE:hive_bsnes> ${CMAKE_CURRENT_BINARY_DIR}/smoke_snes bsnes snes)
endif()
