# The sound design studio: designs patches for the sound core, playing them live through the same
# engine the car runs. Dear ImGui (docking) + imnodes on GLFW / OpenGL 3, miniaudio for sound.
#
#   cmake -S studio -B studio/build && cmake --build studio/build -j && studio/build/sound_studio
cmake_minimum_required(VERSION 3.20)
project(sound_studio C CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

include(FetchContent)
# fetched sources only: none of them is built through its own CMakeLists (SOURCE_SUBDIR points nowhere)
FetchContent_Declare(imgui GIT_REPOSITORY https://github.com/ocornut/imgui.git GIT_TAG v1.93.1-docking GIT_SHALLOW TRUE SOURCE_SUBDIR none)
FetchContent_Declare(imnodes GIT_REPOSITORY https://github.com/Nelarius/imnodes.git GIT_TAG 2d0c280b07b2f62b120034811cc6e41251673961 SOURCE_SUBDIR none)
FetchContent_Declare(miniaudio GIT_REPOSITORY https://github.com/mackron/miniaudio.git GIT_TAG 0.11.26 GIT_SHALLOW TRUE SOURCE_SUBDIR none)
# GLFW: the system's library if there is one (only its headers are fetched), else built from source
find_library(SYSTEM_GLFW NAMES glfw libglfw.so.3)
if(SYSTEM_GLFW)
  FetchContent_Declare(glfw GIT_REPOSITORY https://github.com/glfw/glfw.git GIT_TAG 3.4 GIT_SHALLOW TRUE SOURCE_SUBDIR none)
else()
  set(GLFW_BUILD_DOCS OFF CACHE BOOL "" FORCE)
  set(GLFW_BUILD_TESTS OFF CACHE BOOL "" FORCE)
  set(GLFW_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
  FetchContent_Declare(glfw GIT_REPOSITORY https://github.com/glfw/glfw.git GIT_TAG 3.4 GIT_SHALLOW TRUE)
endif()
FetchContent_MakeAvailable(imgui imnodes miniaudio glfw)

find_package(OpenGL REQUIRED)
find_package(Threads REQUIRED)

# the sound core, as the car runs it
add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../soundcore soundcore EXCLUDE_FROM_ALL)

add_library(studio_deps STATIC
  ${imgui_SOURCE_DIR}/imgui.cpp ${imgui_SOURCE_DIR}/imgui_draw.cpp ${imgui_SOURCE_DIR}/imgui_tables.cpp
  ${imgui_SOURCE_DIR}/imgui_widgets.cpp ${imgui_SOURCE_DIR}/imgui_demo.cpp
  ${imgui_SOURCE_DIR}/misc/cpp/imgui_stdlib.cpp
  ${imgui_SOURCE_DIR}/backends/imgui_impl_glfw.cpp ${imgui_SOURCE_DIR}/backends/imgui_impl_opengl3.cpp
  ${imnodes_SOURCE_DIR}/imnodes.cpp
  ${miniaudio_SOURCE_DIR}/miniaudio.c)
target_include_directories(studio_deps PUBLIC ${imgui_SOURCE_DIR} ${imgui_SOURCE_DIR}/backends ${imgui_SOURCE_DIR}/misc/cpp
  ${imnodes_SOURCE_DIR} ${miniaudio_SOURCE_DIR} ${glfw_SOURCE_DIR}/include)
# miniaudio: playback only, devices loaded at run time (no ALSA / PulseAudio headers needed)
target_compile_definitions(studio_deps PUBLIC MA_NO_ENCODING MA_NO_DECODING MA_NO_GENERATION MA_NO_RESOURCE_MANAGER MA_NO_NODE_GRAPH MA_NO_ENGINE)
if(SYSTEM_GLFW)
  target_link_libraries(studio_deps PUBLIC ${SYSTEM_GLFW})
else()
  target_link_libraries(studio_deps PUBLIC glfw)
endif()
target_link_libraries(studio_deps PUBLIC OpenGL::GL Threads::Threads ${CMAKE_DL_LIBS} m)

add_executable(sound_studio
  src/main.cpp src/audio.cpp src/document.cpp src/graph.cpp src/inspector.cpp src/panels.cpp src/scope.cpp src/png.cpp src/monitor.cpp
    src/curve.cpp
    src/curvedata.cpp
    src/expr.cpp
    src/blocks.cpp
    src/exprdata.cpp
    src/wires.cpp
    src/plot.cpp
    src/character.cpp
    src/charpanel.cpp
    src/automation.cpp
    src/autoview.cpp
    src/blockview.cpp
    src/lessons.cpp
    src/learn.cpp
    src/fieldhelp.cpp
    src/assistant.cpp
    src/assistantpanel.cpp
    src/listen.cpp)
target_include_directories(sound_studio PRIVATE src ${CMAKE_CURRENT_SOURCE_DIR}/../soundcore/tools)
target_compile_options(sound_studio PRIVATE -Wall -Wextra)
target_compile_definitions(sound_studio PRIVATE
  STUDIO_PATCH_DIR="${CMAKE_CURRENT_SOURCE_DIR}/../soundcore/patches"
  STUDIO_EFFECTS_DIR="${CMAKE_CURRENT_SOURCE_DIR}/../soundcore/effects"
  STUDIO_RENDER_DIR="${CMAKE_CURRENT_SOURCE_DIR}/renders")
find_package(ZLIB REQUIRED)
target_link_libraries(sound_studio PRIVATE soundcore studio_deps ZLIB::ZLIB)

# the document model's checks (no window, no sound)
add_executable(studio_tests tests/test_studio.cpp src/document.cpp src/curvedata.cpp src/exprdata.cpp src/wires.cpp src/character.cpp src/automation.cpp src/lessons.cpp src/fieldhelp.cpp src/assistant.cpp src/listen.cpp)
target_include_directories(studio_tests PRIVATE src ${CMAKE_CURRENT_SOURCE_DIR}/../soundcore/tools)
target_compile_definitions(studio_tests PRIVATE STUDIO_PATCH_DIR="${CMAKE_CURRENT_SOURCE_DIR}/../soundcore/patches")
target_link_libraries(studio_tests PRIVATE soundcore ZLIB::ZLIB)
