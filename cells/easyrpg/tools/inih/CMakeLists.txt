cmake_minimum_required(VERSION 3.22)
project(inih C)

# inih is two C files; it ships meson only, so this builds the static library liblcf looks for (libinih + ini.h).
set(INIH_SRC "" CACHE PATH "inih source tree")
add_library(inih STATIC "${INIH_SRC}/ini.c")
target_include_directories(inih PUBLIC "${INIH_SRC}")
set_target_properties(inih PROPERTIES POSITION_INDEPENDENT_CODE ON)
install(TARGETS inih ARCHIVE DESTINATION lib)
install(FILES "${INIH_SRC}/ini.h" DESTINATION include)