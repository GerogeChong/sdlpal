cmake_minimum_required(VERSION 3.16)
project(sdlpal_psp LANGUAGES C CXX)

set(CMAKE_C_STANDARD 99)
set(CMAKE_C_EXTENSIONS ON)
set(CMAKE_CXX_STANDARD 11)

set(PAL_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/..")

file(GLOB PAL_CORE_C   "${PAL_ROOT}/*.c")
file(GLOB PAL_CORE_CPP "${PAL_ROOT}/*.cpp")
file(GLOB PAL_COMPAT_C "${PAL_ROOT}/sdl_compat/*.c")
file(GLOB PAL_ADPLUG_C "${PAL_ROOT}/adplug/*.c")
file(GLOB PAL_ADPLUG_CPP "${PAL_ROOT}/adplug/*.cpp")
file(GLOB PAL_OGG_C    "${PAL_ROOT}/liboggvorbis/src/*.c")
file(GLOB PAL_MAD_C    "${PAL_ROOT}/libmad/*.c")
file(GLOB PAL_TIMIDITY_C "${PAL_ROOT}/timidity/*.c")

list(FILTER PAL_CORE_C EXCLUDE REGEX "/(video|video_gpu|video_glsl|glslp|mini_glloader)\\.c$")

add_executable(sdlpal
  ${PAL_CORE_C}
  ${PAL_CORE_CPP}
  ${PAL_COMPAT_C}
  ${PAL_ADPLUG_C}
  ${PAL_ADPLUG_CPP}
  ${PAL_OGG_C}
  ${PAL_MAD_C}
  ${PAL_TIMIDITY_C}
  "${CMAKE_CURRENT_SOURCE_DIR}/video_psp.c"
  "${CMAKE_CURRENT_SOURCE_DIR}/pal_utils.c"
)

target_include_directories(sdlpal BEFORE PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}"
  "${PAL_ROOT}"
  "${PAL_ROOT}/sdl_compat"
  "${PAL_ROOT}/liboggvorbis/include"
  "${PAL_ROOT}/liboggvorbis/src"
  "${PAL_ROOT}/timidity"
  "$ENV{PSPDEV}/psp/include/SDL2"
)

target_compile_definitions(sdlpal PRIVATE
  PAL_HAS_PLATFORM_SPECIFIC_UTILS
  PAL_NO_LAUNCH_UI
  USE_RIX_MKF_FILE_BUFFER
  _GNU_SOURCE
  FPM_64BIT
)

target_link_options(sdlpal PRIVATE
  -Wl,--wrap=fopen
  -Wl,--wrap=SDL_GetPerformanceCounter
  -Wl,--wrap=SDL_GetPerformanceFrequency
)

target_compile_options(sdlpal PRIVATE
  -O2
  -G0
  -fno-strict-aliasing
  $<$<COMPILE_LANGUAGE:C>:-Wno-incompatible-pointer-types>
)

target_link_libraries(sdlpal PRIVATE
  SDL2main
  SDL2
  GL
  pspvram
  pspaudio
  pspvfpu
  pspdisplay
  pspgu
  pspge
  psphprm
  pspctrl
  psppower
  m
)

create_pbp_file(
  TARGET sdlpal
  TITLE "SDLPAL Smooth 30FPS"
  VERSION "01.00"
  OUTPUT_DIR "${CMAKE_CURRENT_SOURCE_DIR}/out"
)
