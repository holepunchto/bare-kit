cmake_minimum_required(VERSION 3.25)

# Standalone native benchmark of src/queue.c, independent of the Bare build:
#
#   cmake -S bench -B /tmp/bare-kit-bench -DCMAKE_BUILD_TYPE=Release
#   cmake --build /tmp/bare-kit-bench
#   /tmp/bare-kit-bench/bench_queue stream
#   /tmp/bare-kit-bench/bench_queue pingpong
#
# Build outside the repository: the Makefile generator writes files ending in
# .ts that `npm run lint` would otherwise pick up.

project(bare_kit_bench C)

include(FetchContent)

FetchContent_Declare(
  uv
  GIT_REPOSITORY https://github.com/libuv/libuv.git
  GIT_TAG v1.51.0
)

set(LIBUV_BUILD_SHARED OFF CACHE BOOL "" FORCE)
set(LIBUV_BUILD_TESTS OFF CACHE BOOL "" FORCE)

FetchContent_MakeAvailable(uv)

add_executable(bench_queue queue.c ../src/queue.c)

set_target_properties(
  bench_queue
  PROPERTIES
  C_STANDARD 11
)

target_link_libraries(bench_queue PRIVATE uv_a)

# Optional coz (https://github.com/plasma-umass/coz) progress points. Found in
# the usual prefixes or ~/.local; pass -DCOZ_INCLUDE_DIR to override.
find_path(COZ_INCLUDE_DIR coz.h HINTS $ENV{HOME}/.local/include)

if(COZ_INCLUDE_DIR)
  target_include_directories(bench_queue PRIVATE ${COZ_INCLUDE_DIR})
  target_compile_definitions(bench_queue PRIVATE HAVE_COZ)
  target_link_libraries(bench_queue PRIVATE ${CMAKE_DL_LIBS})
endif()
