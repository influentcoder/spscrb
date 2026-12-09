cmake_minimum_required(VERSION 3.20)
project(spscrb LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "" FORCE)
endif()

option(SPSCRB_NATIVE "Compile for the build machine's CPU (-march=native)" ON)
set(SPSCRB_SANITIZE "" CACHE STRING "Sanitizer to build with: thread, address or empty")
set(SPSCRB_BENCH_CAPS "1024,65536" CACHE STRING "Comma-separated queue capacities compiled into the benchmark")
option(SPSCRB_WITH_BOOST "Include boost::lockfree::spsc_queue if found" ON)
option(SPSCRB_WITH_DPDK "Include DPDK rte_ring if found" ON)

# ---- the library: header-only ------------------------------------------------
add_library(spscrb INTERFACE)
target_include_directories(spscrb INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/include)

# ---- common flags for benchmarks and tests -----------------------------------
add_library(spscrb_flags INTERFACE)
target_compile_options(spscrb_flags INTERFACE -Wall -Wextra)
if(CMAKE_BUILD_TYPE STREQUAL "Release")
  target_compile_options(spscrb_flags INTERFACE -O3)
endif()
if(SPSCRB_NATIVE)
  target_compile_options(spscrb_flags INTERFACE -march=native)
endif()
if(SPSCRB_SANITIZE)
  target_compile_options(spscrb_flags INTERFACE -fsanitize=${SPSCRB_SANITIZE} -g -fno-omit-frame-pointer)
  target_link_options(spscrb_flags INTERFACE -fsanitize=${SPSCRB_SANITIZE})
  if(SPSCRB_SANITIZE STREQUAL "thread" AND CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
    # moodycamel uses standalone fences, which TSan cannot model; GCC warns.
    target_compile_options(spscrb_flags INTERFACE -Wno-tsan)
  endif()
endif()
find_package(Threads REQUIRED)
target_link_libraries(spscrb_flags INTERFACE Threads::Threads)

# ---- baselines -----------------------------------------------------------------
add_library(spscrb_baselines INTERFACE)
target_include_directories(spscrb_baselines SYSTEM INTERFACE
  ${CMAKE_CURRENT_SOURCE_DIR}/third_party/rigtorp
  ${CMAKE_CURRENT_SOURCE_DIR}/third_party/folly
  ${CMAKE_CURRENT_SOURCE_DIR}/third_party/folly_shim
  ${CMAKE_CURRENT_SOURCE_DIR}/third_party/moodycamel
  ${CMAKE_CURRENT_SOURCE_DIR}/third_party/atomic_queue)

set(HAVE_BOOST 0)
if(SPSCRB_WITH_BOOST)
  find_path(BOOST_LOCKFREE_DIR boost/lockfree/spsc_queue.hpp)
  if(BOOST_LOCKFREE_DIR)
    set(HAVE_BOOST 1)
    target_include_directories(spscrb_baselines SYSTEM INTERFACE ${BOOST_LOCKFREE_DIR})
  endif()
endif()

set(HAVE_DPDK 0)
if(SPSCRB_WITH_DPDK)
  find_package(PkgConfig QUIET)
  if(PKG_CONFIG_FOUND)
    pkg_check_modules(DPDK QUIET libdpdk)
  endif()
  if(DPDK_FOUND)
    find_library(RTE_RING_LIB rte_ring HINTS ${DPDK_LIBRARY_DIRS})
    find_library(RTE_EAL_LIB rte_eal HINTS ${DPDK_LIBRARY_DIRS})
    if(RTE_RING_LIB AND RTE_EAL_LIB)
      set(HAVE_DPDK 1)
      # Only DPDK's include paths: its pkg-config cflags also carry a -march
      # that would override ours.
      target_include_directories(spscrb_baselines SYSTEM INTERFACE ${DPDK_INCLUDE_DIRS})
      target_compile_options(spscrb_baselines INTERFACE -include rte_config.h)
      target_link_libraries(spscrb_baselines INTERFACE ${RTE_RING_LIB} ${RTE_EAL_LIB})
    endif()
  endif()
endif()
target_compile_definitions(spscrb_baselines INTERFACE
  SPSCRB_HAVE_BOOST=${HAVE_BOOST} SPSCRB_HAVE_DPDK=${HAVE_DPDK})
message(STATUS "spscrb: boost::lockfree ${HAVE_BOOST}, DPDK rte_ring ${HAVE_DPDK}")

# ---- benchmark ------------------------------------------------------------------
add_executable(spscrb_bench bench/bench_main.cpp)
target_include_directories(spscrb_bench PRIVATE bench)
target_link_libraries(spscrb_bench PRIVATE spscrb spscrb_flags spscrb_baselines)
get_target_property(_flags spscrb_flags INTERFACE_COMPILE_OPTIONS)
string(REPLACE ";" " " _flags "${_flags}")
target_compile_definitions(spscrb_bench PRIVATE
  "SPSCRB_CAPS=${SPSCRB_BENCH_CAPS}"
  "SPSCRB_COMPILER=\"${CMAKE_CXX_COMPILER_ID} ${CMAKE_CXX_COMPILER_VERSION}\""
  "SPSCRB_FLAGS=\"${_flags}\"")

# ---- machine-code probes (tools/asm.sh) -----------------------------------------
add_library(spscrb_asm_probes STATIC bench/asm_probes.cpp)
target_include_directories(spscrb_asm_probes PRIVATE bench)
target_link_libraries(spscrb_asm_probes PRIVATE spscrb spscrb_flags spscrb_baselines)

# ---- tests ------------------------------------------------------------------------
enable_testing()
add_executable(spscrb_stress tests/stress.cpp)
target_include_directories(spscrb_stress PRIVATE bench)
target_link_libraries(spscrb_stress PRIVATE spscrb spscrb_flags spscrb_baselines)
add_test(NAME stress COMMAND spscrb_stress)
if(SPSCRB_SANITIZE STREQUAL "thread")
  set_tests_properties(stress PROPERTIES ENVIRONMENT
    "TSAN_OPTIONS=suppressions=${CMAKE_CURRENT_SOURCE_DIR}/tests/tsan.supp halt_on_error=1;SPSCRB_STRESS_N=200000")
endif()
