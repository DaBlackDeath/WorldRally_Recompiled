cmake_minimum_required(VERSION 3.16)
project(wrally_recomp C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_C_STANDARD 99)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release)
endif()

find_package(SDL3 REQUIRED CONFIG)
find_package(OpenGL REQUIRED)

set(TP ${CMAKE_CURRENT_SOURCE_DIR}/third_party)

# The game runs the statically recompiled 68000 program. It is generated from YOUR ROM by
# tools/recomp_pipeline.sh and is not part of the project.
if(NOT EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/generated/recomp_insns.inc OR
   NOT EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/generated/recomp_blocks.inc)
  message(FATAL_ERROR "generated/recomp_insns.inc is missing: run  bash tools/recomp_pipeline.sh roms/wrally.zip  first")
endif()

# --- Vulkan renderer ---
# Only the Vulkan headers and glslangValidator (shaders -> SPIR-V) are needed at build time. The program does not
# link against the Vulkan loader: SDL loads vulkan-1.dll at run time, so wrally.exe still starts without Vulkan
# and then uses OpenGL. MSYS2: pacman -S mingw-w64-x86_64-vulkan-headers mingw-w64-x86_64-glslang
option(WRALLY_VULKAN "Build the Vulkan renderer" ON)
if(WRALLY_VULKAN)
  find_path(VULKAN_HEADERS_DIR vulkan/vulkan.h HINTS $ENV{VULKAN_SDK}/include)
  find_program(GLSLANG_VALIDATOR NAMES glslangValidator glslang HINTS $ENV{VULKAN_SDK}/bin)
  if(NOT VULKAN_HEADERS_DIR OR NOT GLSLANG_VALIDATOR)
    message(WARNING "Vulkan headers or glslangValidator not found: building without the Vulkan renderer (OpenGL only)")
    set(WRALLY_VULKAN OFF)
  endif()
endif()

# --- miniz (zip reading, PNG writing) ---
add_library(miniz STATIC ${TP}/miniz/miniz.c)
target_include_directories(miniz PUBLIC ${TP}/miniz)
target_compile_options(miniz PRIVATE -w -O2)

set(WRALLY_SOURCES
  src/main.cpp
  src/machine.cpp
  src/video.cpp
  src/oki6295.cpp
  src/mcu8051.cpp
  src/recomp_cpu.cpp
  src/cheats.cpp
  src/ini.cpp
  src/menu.cpp
  src/renderer.cpp
  src/gl_renderer.cpp
  src/bezel.cpp
  src/romset.cpp)

if(WRALLY_VULKAN)
  # GLSL 450 -> SPIR-V as C arrays (shaders/*.h in the build folder)
  set(SHADER_OUT ${CMAKE_CURRENT_BINARY_DIR}/shaders)
  file(MAKE_DIRECTORY ${SHADER_OUT})
  set(SHADER_HEADERS)
  # source file : name of the C array in the header
  foreach(entry quad.vert:kQuadVertSpv crt.frag:kCrtFragSpv blit.frag:kBlitFragSpv)
    string(REPLACE ":" ";" entry ${entry})
    list(GET entry 0 sh)
    list(GET entry 1 var)
    string(REPLACE "." "_" base ${sh})   # quad.vert -> quad_vert.h
    set(out ${SHADER_OUT}/${base}.h)
    add_custom_command(
      OUTPUT ${out}
      COMMAND ${GLSLANG_VALIDATOR} -V --target-env vulkan1.0 --vn ${var} -o ${out} ${CMAKE_CURRENT_SOURCE_DIR}/src/shaders/${sh}
      DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/src/shaders/${sh}
      COMMENT "SPIR-V: ${sh}"
      VERBATIM)
    list(APPEND SHADER_HEADERS ${out})
  endforeach()
  add_custom_target(wrally_shaders DEPENDS ${SHADER_HEADERS})
  list(APPEND WRALLY_SOURCES src/vk_renderer.cpp)
  # VkXxxInfo x{VK_STRUCTURE_TYPE_...}: the remaining members are zero on purpose
  set_source_files_properties(src/vk_renderer.cpp PROPERTIES COMPILE_OPTIONS "-Wno-missing-field-initializers")
endif()

if(WIN32)
  # the launcher window (wrally.exe without arguments, Dear ImGui) and the program manifest
  enable_language(RC)
  list(APPEND WRALLY_SOURCES src/launcher.cpp src/bloodbro.rc)

  # --- Dear ImGui (MIT) with the SDL3 and OpenGL 2 backends ---
  add_library(imgui STATIC
    ${TP}/imgui/imgui.cpp
    ${TP}/imgui/imgui_draw.cpp
    ${TP}/imgui/imgui_tables.cpp
    ${TP}/imgui/imgui_widgets.cpp
    ${TP}/imgui/imgui_impl_sdl3.cpp
    ${TP}/imgui/imgui_impl_opengl2.cpp)
  target_include_directories(imgui PUBLIC ${TP}/imgui)
  target_link_libraries(imgui PRIVATE SDL3::Headers)
  target_compile_options(imgui PRIVATE -w -O2)
  target_link_libraries(imgui PUBLIC OpenGL::GL imm32)   # imm32: IME support of the text fields
endif()

add_executable(wrally ${WRALLY_SOURCES})
target_include_directories(wrally PRIVATE recomp generated third_party/stb)
target_link_libraries(wrally PRIVATE miniz OpenGL::GL)
if(WRALLY_VULKAN)
  add_dependencies(wrally wrally_shaders)
  target_include_directories(wrally PRIVATE ${SHADER_OUT} ${VULKAN_HEADERS_DIR})
  target_compile_definitions(wrally PRIVATE WRALLY_HAVE_VULKAN VK_NO_PROTOTYPES)
endif()
if(WIN32)
  target_link_libraries(wrally PRIVATE imgui)
endif()
target_compile_options(wrally PRIVATE -Wall -Wextra -Wno-unused-parameter)

if(MINGW)
  # one self-contained exe: SDL3, libstdc++, libgcc and winpthread linked in (only Windows system DLLs remain;
  # vulkan-1.dll and opengl32.dll come with the graphics driver / Windows and are loaded at run time)
  if(NOT TARGET SDL3::SDL3-static)
    message(FATAL_ERROR "the static SDL3 library is missing (MSYS2: pacman -S mingw-w64-x86_64-sdl3)")
  endif()
  target_link_libraries(wrally PRIVATE SDL3::SDL3-static comdlg32)
  target_link_options(wrally PRIVATE -static)
  # GUI program: no console window opens when the game is started by double-click. When it is started
  # from a terminal, the program attaches to that terminal (see attach_console_if_needed()).
  option(BLOODBRO_CONSOLE "Build wrally.exe as a console program (always shows a console window)" OFF)
  if(NOT BLOODBRO_CONSOLE)
    target_link_options(wrally PRIVATE -mwindows)
  endif()
else()
  target_link_libraries(wrally PRIVATE SDL3::SDL3)
endif()

# stb_image.h defines a few helpers that this program does not use
set_source_files_properties(src/bezel.cpp PROPERTIES COMPILE_OPTIONS "-Wno-unused-function")

# Tests of the menu logic, the cheat engine and the ini reader (no ROM needed), only built on request:
# cmake -S . -B build -DBLOODBRO_TESTS=ON && cmake --build build, then build/menu_test and build/bezel_test
option(BLOODBRO_TESTS "Build the test programs menu_test and bezel_test" OFF)
# Memory checks for the tests: cmake -S . -B build_asan -DBLOODBRO_TESTS=ON -DBLOODBRO_SANITIZE=ON
option(BLOODBRO_SANITIZE "Build the test programs with AddressSanitizer and UBSan" OFF)

if(BLOODBRO_TESTS)
  add_executable(menu_test tests/menu_test.cpp src/cheats.cpp src/ini.cpp src/menu.cpp)
  target_include_directories(menu_test PRIVATE src)

  add_executable(bezel_test tests/bezel_test.cpp src/bezel.cpp third_party/miniz/miniz.c)
  target_include_directories(bezel_test PRIVATE src third_party/stb third_party/miniz)
  target_compile_options(bezel_test PRIVATE -w)

  if(MINGW)
    foreach(t menu_test bezel_test)
      target_link_options(${t} PRIVATE -static)
    endforeach()
  endif()

  if(BLOODBRO_SANITIZE)
    foreach(t menu_test bezel_test)
      target_compile_options(${t} PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer -g)
      target_link_options(${t} PRIVATE -fsanitize=address,undefined)
    endforeach()
  endif()
endif()
