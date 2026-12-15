cmake_minimum_required(VERSION 3.22)
project(pixman C)

# pixman 0.46 only ships meson/autotools. This builds the same static library from its own sources: plain C, no SIMD
# (the hand-written NEON assembly is skipped; shortcut: add it when drawing speed matters), same config.h switches meson sets.
set(PIXMAN_SRC "" CACHE PATH "pixman source tree")
set(PS "${PIXMAN_SRC}/pixman")
file(READ "${PIXMAN_SRC}/meson.build" MESON)
string(REGEX MATCH "version : '([0-9]+)\\.([0-9]+)\\.([0-9]+)'" _ "${MESON}")
set(PIXMAN_VERSION_MAJOR ${CMAKE_MATCH_1})
set(PIXMAN_VERSION_MINOR ${CMAKE_MATCH_2})
set(PIXMAN_VERSION_MICRO ${CMAKE_MATCH_3})
configure_file("${PS}/pixman-version.h.in" "${CMAKE_BINARY_DIR}/gen/pixman-version.h")
file(WRITE "${CMAKE_BINARY_DIR}/gen/pixman-config.h" "
#define PACKAGE \"pixman\"
#define HAVE_PTHREADS 1
#define TLS __thread
#define TOOLCHAIN_SUPPORTS_ATTRIBUTE_CONSTRUCTOR 1
#define TOOLCHAIN_SUPPORTS_ATTRIBUTE_DESTRUCTOR 1
#define HAVE_BUILTIN_CLZ 1
#define HAVE_GCC_VECTOR_EXTENSIONS 1
#define SIZEOF_LONG 8
")

set(FILES pixman.c pixman-access.c pixman-access-accessors.c pixman-arm.c pixman-bits-image.c pixman-combine32.c
    pixman-combine-float.c pixman-conical-gradient.c pixman-edge.c pixman-edge-accessors.c pixman-fast-path.c
    pixman-filter.c pixman-glyph.c pixman-general.c pixman-gradient-walker.c pixman-image.c pixman-implementation.c
    pixman-linear-gradient.c pixman-matrix.c pixman-mips.c pixman-noop.c pixman-ppc.c pixman-radial-gradient.c
    pixman-region16.c pixman-region32.c pixman-region64f.c pixman-riscv.c pixman-solid-fill.c pixman-timer.c
    pixman-trap.c pixman-utils.c pixman-x86.c)
list(TRANSFORM FILES PREPEND "${PS}/")
add_library(pixman-1 STATIC ${FILES})
target_include_directories(pixman-1 PRIVATE "${CMAKE_BINARY_DIR}/gen" "${PS}")
target_compile_definitions(pixman-1 PRIVATE HAVE_CONFIG_H)
set_target_properties(pixman-1 PROPERTIES POSITION_INDEPENDENT_CODE ON C_STANDARD 99)
install(TARGETS pixman-1 ARCHIVE DESTINATION lib)
install(FILES "${PS}/pixman.h" "${CMAKE_BINARY_DIR}/gen/pixman-version.h" DESTINATION include/pixman-1)
