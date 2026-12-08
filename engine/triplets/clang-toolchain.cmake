# Builds sanitized dependencies with the same clang as our code. Sanitizer runtimes differ between
# compilers: Abseil built by GCC with -fsanitize=undefined calls GCC's vptr-check symbols, which
# clang's runtime does not define, so clang-linked binaries fail to link.
set(CMAKE_C_COMPILER clang-21)
set(CMAKE_CXX_COMPILER clang++-21)
# vcpkg includes this file from its scripts/buildsystems/vcpkg.cmake, and its own Linux toolchain
# sits beside that directory. The including file is the one path known both in port builds and
# in the try_compile projects that detect the compiler.
cmake_path(GET CMAKE_PARENT_LIST_FILE PARENT_PATH vcpkg_buildsystems_dir)
include("${vcpkg_buildsystems_dir}/../toolchains/linux.cmake")
