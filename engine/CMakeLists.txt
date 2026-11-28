cmake_minimum_required(VERSION 3.28)
project(osprey_engine LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

set(OSPREY_SANITIZERS "" CACHE STRING "Comma-separated -fsanitize= list for our targets, empty for none")
option(OSPREY_BUILD_FUZZERS "Build libFuzzer targets; requires Clang" OFF)

find_package(absl CONFIG REQUIRED)
find_package(GTest CONFIG REQUIRED)
find_package(benchmark CONFIG REQUIRED)
find_package(utf8proc CONFIG REQUIRED)
# libstemmer installs a header and a static library but no CMake package.
find_path(LIBSTEMMER_INCLUDE_DIR libstemmer.h REQUIRED)
find_library(LIBSTEMMER_LIBRARY stemmer REQUIRED)

# Warnings are errors and exceptions are off on every target we compile; dependencies keep their
# own flags. The no-exceptions rule is enforced by the compiler rather than by review.
function(osprey_target_options target)
  target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic -Werror -fno-exceptions)
  if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    # Abseil's CHECK macros expand to Clang's _Nullable and _Nonnull annotations inside our code;
    # -Wpedantic reports them as an extension even though Clang is the compiler that defines them.
    target_compile_options(${target} PRIVATE -Wno-nullability-extension)
  endif()
  if(OSPREY_SANITIZERS)
    target_compile_options(${target} PRIVATE -fsanitize=${OSPREY_SANITIZERS} -fno-omit-frame-pointer
                                             -fno-sanitize-recover=all)
    target_link_options(${target} PRIVATE -fsanitize=${OSPREY_SANITIZERS})
  endif()
  if(OSPREY_BUILD_FUZZERS)
    # Coverage instrumentation lets libFuzzer see which branches an input reaches.
    target_compile_options(${target} PRIVATE -fsanitize=fuzzer-no-link)
  endif()
endfunction()

add_library(osprey_base src/osprey/base/varint.cc)
target_include_directories(osprey_base PUBLIC src)
target_link_libraries(osprey_base PUBLIC absl::status absl::statusor)
osprey_target_options(osprey_base)

add_library(osprey_text src/osprey/text/analyzer.cc src/osprey/text/token_folder.cc)
target_include_directories(osprey_text PUBLIC src PRIVATE ${LIBSTEMMER_INCLUDE_DIR})
target_link_libraries(osprey_text PUBLIC absl::flat_hash_set absl::status absl::statusor
                      PRIVATE absl::check utf8proc::utf8proc ${LIBSTEMMER_LIBRARY})
osprey_target_options(osprey_text)

enable_testing()
include(GoogleTest)

add_executable(osprey_base_test tests/base/varint_test.cc)
target_link_libraries(osprey_base_test PRIVATE osprey_base GTest::gtest_main)
osprey_target_options(osprey_base_test)
gtest_discover_tests(osprey_base_test)

add_executable(osprey_text_test tests/text/analyzer_test.cc)
target_link_libraries(osprey_text_test PRIVATE osprey_text utf8proc::utf8proc GTest::gmock GTest::gtest_main)
osprey_target_options(osprey_text_test)
gtest_discover_tests(osprey_text_test)

add_executable(osprey_analyzer_benchmark bench/analyzer_benchmark.cc)
target_link_libraries(osprey_analyzer_benchmark PRIVATE osprey_text absl::check benchmark::benchmark_main)
osprey_target_options(osprey_analyzer_benchmark)

if(OSPREY_BUILD_FUZZERS)
  add_executable(osprey_analyzer_fuzzer fuzz/analyzer_fuzzer.cc)
  target_link_libraries(osprey_analyzer_fuzzer PRIVATE osprey_text absl::check utf8proc::utf8proc)
  osprey_target_options(osprey_analyzer_fuzzer)
  target_link_options(osprey_analyzer_fuzzer PRIVATE -fsanitize=fuzzer)
endif()
