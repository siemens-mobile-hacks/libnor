cmake_minimum_required(VERSION 3.15)

project(libnor LANGUAGES C)

add_library(nor STATIC
	src/nor.c
	src/nor-amd.c
	src/nor-block.c
	src/nor-intel.c
	src/nor-sync.c
)
add_library(libnor::nor ALIAS nor)
target_compile_features(nor PRIVATE c_std_11)
target_include_directories(nor PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)
# __nor_xip moves a function to RAM. LTO could inline it into a caller outside RAM, a jump table would stay in .rodata.
set_target_properties(nor PROPERTIES INTERPROCEDURAL_OPTIMIZATION OFF)
target_compile_options(nor PRIVATE -fno-lto -fno-jump-tables)
