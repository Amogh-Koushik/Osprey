cmake_minimum_required(VERSION 3.28)
project(osprey_engine LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

set(OSPREY_SANITIZERS "" CACHE STRING "Comma-separated -fsanitize= list for our targets, empty for none")
option(OSPREY_BUILD_FUZZERS "Build libFuzzer targets; requires Clang" OFF)
option(OSPREY_BUILD_PYTHON "Build the Python module for the store" OFF)
option(OSPREY_BUILD_LEVELDB_BENCH "Build the benchmark that compares against LevelDB" OFF)
option(OSPREY_BUILD_IO_BENCH "Build the read-path benchmark that includes io_uring" OFF)
if(OSPREY_BUILD_PYTHON)
  # The module is a shared library, so the static libraries linked into it must be PIC.
  set(CMAKE_POSITION_INDEPENDENT_CODE ON)
endif()

find_package(absl CONFIG REQUIRED)
find_package(GTest CONFIG REQUIRED)
find_package(benchmark CONFIG REQUIRED)
find_package(utf8proc CONFIG REQUIRED)
find_package(xxHash CONFIG REQUIRED)
find_package(lz4 CONFIG REQUIRED)
find_package(zstd CONFIG REQUIRED)
find_package(protobuf CONFIG REQUIRED)
# libstemmer installs a header and a static library but no CMake package.
find_path(LIBSTEMMER_INCLUDE_DIR libstemmer.h REQUIRED)
find_library(LIBSTEMMER_LIBRARY stemmer REQUIRED)

# Warnings are errors and exceptions are off on every target we compile; dependencies keep their
# own flags. The no-exceptions rule is enforced by the compiler rather than by review.
# Sanitizers change how some headers lay out their types (protobuf adds a member to every message
# under ThreadSanitizer), so every target that shares those types needs the same flags, including
# the generated code, which gets these but not our warning flags.
function(osprey_sanitizer_options target)
  if(OSPREY_SANITIZERS)
    target_compile_options(${target} PRIVATE -fsanitize=${OSPREY_SANITIZERS} -fno-omit-frame-pointer
                                             -fno-sanitize-recover=all)
    target_link_options(${target} PRIVATE -fsanitize=${OSPREY_SANITIZERS})
  endif()
endfunction()

function(osprey_target_options target)
  target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic -Werror -fno-exceptions)
  if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    # Abseil's CHECK macros expand to Clang's _Nullable and _Nonnull annotations inside our code;
    # -Wpedantic reports them as an extension even though Clang is the compiler that defines them.
    target_compile_options(${target} PRIVATE -Wno-nullability-extension)
  endif()
  osprey_sanitizer_options(${target})
  if(OSPREY_BUILD_FUZZERS)
    # Coverage instrumentation lets libFuzzer see which branches an input reaches.
    target_compile_options(${target} PRIVATE -fsanitize=fuzzer-no-link)
  endif()
endfunction()

add_library(osprey_base src/osprey/base/varint.cc src/osprey/base/coding.cc src/osprey/base/arena.cc)
target_include_directories(osprey_base PUBLIC src)
# absl::check is public because header-only code built on this library (the skiplist) uses CHECK.
target_link_libraries(osprey_base PUBLIC absl::check absl::status absl::statusor PRIVATE absl::bits)
osprey_target_options(osprey_base)

add_library(osprey_text src/osprey/text/analyzer.cc src/osprey/text/token_folder.cc)
target_include_directories(osprey_text PUBLIC src PRIVATE ${LIBSTEMMER_INCLUDE_DIR})
target_link_libraries(osprey_text PUBLIC absl::flat_hash_set absl::status absl::statusor
                      PRIVATE absl::check utf8proc::utf8proc ${LIBSTEMMER_LIBRARY})
osprey_target_options(osprey_text)

add_library(osprey_store src/osprey/store/mem_env.cc src/osprey/store/posix_env.cc
                         src/osprey/store/fault_injection_env.cc src/osprey/store/write_batch.cc
                         src/osprey/store/log_writer.cc src/osprey/store/log_reader.cc
                         src/osprey/store/dbformat.cc src/osprey/store/memtable.cc
                         src/osprey/store/block_builder.cc src/osprey/store/block.cc
                         src/osprey/store/bloom.cc src/osprey/store/table_format.cc
                         src/osprey/store/table_builder.cc src/osprey/store/table.cc
                         src/osprey/store/block_cache.cc src/osprey/store/merging_iterator.cc
                         src/osprey/store/version_edit.cc src/osprey/store/filename.cc
                         src/osprey/store/version_set.cc src/osprey/store/table_cache.cc
                         src/osprey/store/db_iterator.cc src/osprey/store/db.cc
                         src/osprey/store/compaction.cc src/osprey/store/level_iterator.cc)
target_include_directories(osprey_store PUBLIC src)
target_link_libraries(osprey_store PUBLIC osprey_base absl::status absl::statusor absl::synchronization
                      absl::flat_hash_map absl::flat_hash_set PRIVATE absl::check absl::crc32c absl::strings
                      absl::time xxHash::xxhash zstd::libzstd)
osprey_target_options(osprey_store)

enable_testing()
include(GoogleTest)

add_executable(osprey_base_test tests/base/varint_test.cc tests/base/coding_test.cc
                                tests/base/arena_test.cc)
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
  add_executable(osprey_block_fuzzer fuzz/block_fuzzer.cc)
  target_link_libraries(osprey_block_fuzzer PRIVATE osprey_store absl::check)
  osprey_target_options(osprey_block_fuzzer)
  target_link_options(osprey_block_fuzzer PRIVATE -fsanitize=fuzzer)
  add_executable(osprey_table_fuzzer fuzz/table_fuzzer.cc)
  target_link_libraries(osprey_table_fuzzer PRIVATE osprey_store absl::check)
  osprey_target_options(osprey_table_fuzzer)
  target_link_options(osprey_table_fuzzer PRIVATE -fsanitize=fuzzer)
  add_executable(osprey_log_fuzzer fuzz/log_fuzzer.cc)
  target_link_libraries(osprey_log_fuzzer PRIVATE osprey_store absl::check)
  osprey_target_options(osprey_log_fuzzer)
  target_link_options(osprey_log_fuzzer PRIVATE -fsanitize=fuzzer)
endif()

if(OSPREY_BUILD_FUZZERS)
  add_executable(osprey_postings_fuzzer fuzz/postings_fuzzer.cc)
  target_link_libraries(osprey_postings_fuzzer PRIVATE osprey_index absl::check)
  osprey_target_options(osprey_postings_fuzzer)
  target_link_options(osprey_postings_fuzzer PRIVATE -fsanitize=fuzzer)
  add_executable(osprey_dictionary_fuzzer fuzz/dictionary_fuzzer.cc)
  target_link_libraries(osprey_dictionary_fuzzer PRIVATE osprey_index absl::check)
  osprey_target_options(osprey_dictionary_fuzzer)
  target_link_options(osprey_dictionary_fuzzer PRIVATE -fsanitize=fuzzer)
endif()

add_executable(osprey_store_test tests/store/env_test.cc tests/store/fault_injection_env_test.cc
                                 tests/store/write_batch_test.cc tests/store/log_test.cc
                                 tests/store/skiplist_test.cc tests/store/memtable_test.cc
                                 tests/store/block_test.cc tests/store/bloom_test.cc
                                 tests/store/table_test.cc tests/store/block_cache_test.cc
                                 tests/store/merging_iterator_test.cc tests/store/version_edit_test.cc
                                 tests/store/version_set_test.cc tests/store/db_test.cc
                                 tests/store/compaction_test.cc tests/store/snapshot_test.cc
                                 tests/store/crash_test.cc tests/store/model_test.cc
                                 tests/store/corruption_test.cc tests/store/level_iterator_test.cc)
target_link_libraries(osprey_store_test PRIVATE osprey_store GTest::gmock GTest::gtest_main)
osprey_target_options(osprey_store_test)
gtest_discover_tests(osprey_store_test)

add_executable(osprey_compression_benchmark bench/compression_benchmark.cc)
target_link_libraries(osprey_compression_benchmark PRIVATE osprey_store absl::check lz4::lz4 zstd::libzstd
                      benchmark::benchmark_main)
osprey_target_options(osprey_compression_benchmark)

if(OSPREY_BUILD_PYTHON)
  find_package(Python 3.14 EXACT COMPONENTS Interpreter Development.Module REQUIRED)
  find_package(pybind11 CONFIG REQUIRED)
  pybind11_add_module(_store python/store_module.cc)
  target_link_libraries(_store PRIVATE osprey_store)
  # pybind11 reports errors with C++ exceptions, so this one target is built with them; the
  # binding code itself never throws and returns statuses instead.
  target_compile_options(_store PRIVATE -Wall -Wextra -Wpedantic -Werror -fexceptions)
  if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    target_compile_options(_store PRIVATE -Wno-nullability-extension)
  endif()
endif()

add_executable(osprey_db_bench bench/db_bench.cc bench/osprey_store.cc bench/engines_osprey.cc)
target_link_libraries(osprey_db_bench PRIVATE osprey_store absl::check absl::flags absl::flags_parse
                      absl::str_format absl::strings)
osprey_target_options(osprey_db_bench)

add_executable(osprey_store_read_benchmark bench/store_read_benchmark.cc)
target_link_libraries(osprey_store_read_benchmark PRIVATE osprey_store absl::check absl::flags
                                                          absl::flags_parse absl::str_format)
osprey_target_options(osprey_store_read_benchmark)

# The same benchmark with LevelDB linked in for comparison; LevelDB is fetched only when the
# leveldb-bench vcpkg feature is on.
if(OSPREY_BUILD_LEVELDB_BENCH)
  find_package(leveldb CONFIG REQUIRED)
  add_executable(osprey_compare_bench bench/db_bench.cc bench/osprey_store.cc bench/leveldb_store.cc
                                      bench/engines_compare.cc)
  target_link_libraries(osprey_compare_bench PRIVATE osprey_store leveldb::leveldb absl::check
                        absl::flags absl::flags_parse absl::str_format absl::strings)
  osprey_target_options(osprey_compare_bench)
  # LevelDB is built without RTTI, so classes derived from its interfaces must be too, or they
  # need type information LevelDB never emitted.
  set_source_files_properties(bench/leveldb_store.cc TARGET_DIRECTORY osprey_compare_bench
                              PROPERTIES COMPILE_OPTIONS -fno-rtti)
endif()

# Messages shared by the engine and the Python services. Generated code is compiled without our
# warning flags, since its style is protoc's and not ours.
add_library(osprey_proto ${CMAKE_CURRENT_SOURCE_DIR}/../proto/osprey/v1/segment.proto
                         ${CMAKE_CURRENT_SOURCE_DIR}/../proto/ciff/ciff.proto)
target_link_libraries(osprey_proto PUBLIC protobuf::libprotobuf)
osprey_sanitizer_options(osprey_proto)
protobuf_generate(TARGET osprey_proto IMPORT_DIRS ${CMAKE_CURRENT_SOURCE_DIR}/../proto
                  PROTOC_OUT_DIR ${CMAKE_CURRENT_BINARY_DIR}/proto)
target_include_directories(osprey_proto SYSTEM PUBLIC ${CMAKE_CURRENT_BINARY_DIR}/proto)

add_library(osprey_index src/osprey/index/bitpack.cc src/osprey/index/postings.cc
                         src/osprey/index/ciff.cc
                         src/osprey/index/bm25.cc
                         src/osprey/index/dictionary.cc
                         src/osprey/index/block_source.cc
                         src/osprey/index/stored.cc
                         src/osprey/index/segment_builder.cc src/osprey/index/segment.cc
                         src/osprey/index/postings_buffer.cc src/osprey/index/segment_writer.cc
                         src/osprey/index/shard_builder.cc src/osprey/index/index_builder.cc)
target_include_directories(osprey_index PUBLIC src)
target_link_libraries(osprey_index PUBLIC osprey_base osprey_store osprey_text osprey_proto absl::flat_hash_map
                      absl::status absl::statusor
                      absl::synchronization PRIVATE absl::check absl::crc32c absl::strings
                      xxHash::xxhash zstd::libzstd)
osprey_target_options(osprey_index)

add_executable(osprey_index_test tests/index/bitpack_test.cc tests/index/postings_test.cc
                                 tests/index/bm25_test.cc
                                 tests/index/dictionary_test.cc
                                 tests/index/block_source_test.cc
                                 tests/index/stored_test.cc
                                 tests/index/segment_test.cc
                                 tests/index/shard_builder_test.cc
                                 tests/index/ciff_test.cc)
target_link_libraries(osprey_index_test PRIVATE osprey_index GTest::gmock GTest::gtest_main)
osprey_target_options(osprey_index_test)
gtest_discover_tests(osprey_index_test)

add_executable(osprey_index_tool tools/osprey_index.cc)
set_target_properties(osprey_index_tool PROPERTIES OUTPUT_NAME osprey_index)
target_link_libraries(osprey_index_tool PRIVATE osprey_index osprey_store absl::status absl::statusor
                      absl::strings)
osprey_target_options(osprey_index_tool)

# mmap, pread and io_uring compared on random reads; liburing is fetched only with the io-bench
# vcpkg feature and installs a library and a header but no CMake package.
if(OSPREY_BUILD_IO_BENCH)
  find_path(LIBURING_INCLUDE_DIR liburing.h REQUIRED)
  find_library(LIBURING_LIBRARY uring REQUIRED)
  add_executable(osprey_io_benchmark bench/io_benchmark.cc)
  target_include_directories(osprey_io_benchmark PRIVATE ${LIBURING_INCLUDE_DIR})
  target_link_libraries(osprey_io_benchmark PRIVATE ${LIBURING_LIBRARY} absl::check absl::flags
                        absl::flags_parse absl::str_format absl::strings)
  osprey_target_options(osprey_io_benchmark)
endif()
