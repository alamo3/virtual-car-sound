# The shared native sound engine: one implementation for the Raspberry Pi player, Open Blue
# (through JNI) and offline rendering.
cmake_minimum_required(VERSION 3.16)
project(soundcore CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

add_library(soundcore STATIC
  src/dct.cpp src/voices.cpp src/v8.cpp src/hypercar.cpp src/jet.cpp src/warp.cpp
  src/effects.cpp src/engine.cpp src/tires.cpp src/patch.cpp src/loopset.cpp)
target_include_directories(soundcore PUBLIC src)
# a loop set's recordings are measured side by side (std::async)
find_package(Threads REQUIRED)
target_link_libraries(soundcore PUBLIC Threads::Threads)
target_compile_options(soundcore PRIVATE -Wall -Wextra -fopenmp-simd)
# Debug builds bounds-check every vector access (an off-by-one read once fed garbage into a delay's feedback)
target_compile_definitions(soundcore PUBLIC $<$<CONFIG:Debug>:_GLIBCXX_ASSERTIONS>)
# built on the Pi itself: tune for its processor (NEON on a Pi 3 / 4 / 5 running 32-bit Raspberry Pi OS)
include(CheckCXXCompilerFlag)
if(NOT CMAKE_CROSSCOMPILING AND CMAKE_SYSTEM_PROCESSOR MATCHES "^(arm|aarch64)")
  check_cxx_compiler_flag("-mcpu=native" HAVE_MCPU_NATIVE)
  if(HAVE_MCPU_NATIVE)
    target_compile_options(soundcore PUBLIC -mcpu=native)
  endif()
endif()

# offline: render a drive to WAV and report levels and speed
add_executable(sc_render tools/render.cpp)
target_link_libraries(sc_render soundcore)

enable_testing()
add_executable(sc_tests tests/test_core.cpp)
target_link_libraries(sc_tests soundcore)
target_compile_definitions(sc_tests PRIVATE SC_PATCH_DIR="${CMAKE_SOURCE_DIR}/patches")
add_test(NAME soundcore COMMAND sc_tests ${CMAKE_SOURCE_DIR}/../../open-blue-android/app/src/main/assets/effects)

# the Pi player (ALSA); only where ALSA is available
find_package(ALSA QUIET)
if(ALSA_FOUND)
  add_executable(sc_player tools/player.cpp)
  target_link_libraries(sc_player soundcore ALSA::ALSA pthread)
endif()

# what the loops node finds in a recording (revs, cycles, orders), and an A/B of its resyntheses
add_executable(sc_analyze tools/analyze.cpp)
target_link_libraries(sc_analyze soundcore)
