# Copies the GBA.emu core to the build tree with its C++ module imports swapped for the shim include.
# The upstream submodule is never modified. A file is only rewritten when its content changes, so
# configuring again does not rebuild everything.
function(hive_patch_core UPSTREAM_SRC OUT_DIR)
  file(GLOB_RECURSE files RELATIVE "${UPSTREAM_SRC}" "${UPSTREAM_SRC}/core/*")
  foreach(f IN LISTS files)
    file(READ "${UPSTREAM_SRC}/${f}" text)
    string(REGEX REPLACE "(^|\n)import [A-Za-z_]+;" "\\1#include \"hive_shim.hh\"" patched "${text}")
    set(dest "${OUT_DIR}/${f}")
    set(old "")
    if(EXISTS "${dest}")
      file(READ "${dest}" old)
    endif()
    if(NOT old STREQUAL patched)
      file(WRITE "${dest}" "${patched}")
    endif()
  endforeach()
endfunction()