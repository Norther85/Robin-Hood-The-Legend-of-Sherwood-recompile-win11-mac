# pcrecomp_hle_executable(<target> SOURCES <port sources...>
#                         [GEN_DIR <dir>] [MEM_BASE <address>] [DEFINES <d>...])
#
# A lifted Win32 game as a native program on runtime/win32hle: macOS (Apple
# silicon or Intel) or Linux, no Windows and no Wine. Links the port's own
# sources (one of them calls apphost_main, runtime/win32hle/apphost.h), every
# win32hle module, runtime/cdda (CD audio from the disc image) and the
# generated C under GEN_DIR (default src/recomp/gen, compiled as
# pcrecomp_gen.cmake compiles it).
#
# The guest's 4 GB is one mapping at MEM_BASE (default 0x100000000000, 16 TB),
# a constant the lifted code adds to every address (RECOMP_MEM_BASE). SDL2 and
# SDL2_ttf are required, ffmpeg (movies, Bink, Miles' codecs) used when
# pkg-config finds it. On macOS the main thread, where the game runs because
# only it may own a window, is linked with a 64 MB stack like the Windows
# hosts' game thread (on Linux it is RLIMIT_STACK's: ulimit -s 65536).
#
#   include(${PCRECOMP}/cmake/pcrecomp_hle.cmake)
#   pcrecomp_hle_executable(commandos SOURCES mac/port.c)
#
# tools/macport/macport.py doctor --fix installs what it needs (Homebrew:
# sdl2 sdl2_ttf ffmpeg pkgconf cmake ninja); docs/MACOS.md is the guide.
include(${CMAKE_CURRENT_LIST_DIR}/pcrecomp_gen.cmake)
set(PCRECOMP_HLE_RUNTIME "${CMAKE_CURRENT_LIST_DIR}/../runtime")
if(APPLE)
  enable_language(OBJC)   # win32hle's screen_fsr.m (the fsr scaling: Metal) and menubar.m (the top bar: AppKit)
endif()

function(pcrecomp_hle_executable target)
  cmake_parse_arguments(H "" "GEN_DIR;MEM_BASE" "SOURCES;DEFINES" ${ARGN})
  if(NOT H_GEN_DIR)
    set(H_GEN_DIR "${CMAKE_CURRENT_SOURCE_DIR}/src/recomp/gen")
  endif()
  if(NOT H_MEM_BASE)
    set(H_MEM_BASE 0x100000000000ull)
  endif()
  set(rt "${PCRECOMP_HLE_RUNTIME}")
  file(GLOB hle CONFIGURE_DEPENDS "${rt}/win32hle/*.c")
  list(FILTER hle EXCLUDE REGEX "_selftest\\.c$")
  if(APPLE)
    list(APPEND hle "${rt}/win32hle/screen_fsr.m" "${rt}/win32hle/menubar.m")
  endif()
  add_executable(${target} ${H_SOURCES} ${hle} "${rt}/cdda/cdda.c")
  pcrecomp_gen_sources(${target} DIR "${H_GEN_DIR}")
  if(PCRECOMP_GEN_OPT AND CMAKE_GENERATOR MATCHES "Ninja")
    # Optimised, the biggest generated files take clang 2 GB each, and a job for
    # every core would run a 16 GB Mac out of memory (and its disk, which macOS
    # swaps to, out of space): one for every 4 GB.
    cmake_host_system_information(RESULT mem QUERY TOTAL_PHYSICAL_MEMORY)
    math(EXPR jobs "${mem} / 4000")
    if(jobs LESS 1)
      set(jobs 1)
    endif()
    set_property(GLOBAL APPEND PROPERTY JOB_POOLS pcrecomp_gen=${jobs})
    set_target_properties(${target} PROPERTIES JOB_POOL_COMPILE pcrecomp_gen)
  endif()
  target_include_directories(${target} PRIVATE
    "${rt}/recomp32" "${rt}/win32hle" "${rt}" "${H_GEN_DIR}" "${CMAKE_CURRENT_SOURCE_DIR}/src/runtime")
  target_compile_definitions(${target} PRIVATE
    RECOMP_MEM_BASE=${H_MEM_BASE} RECOMP_LOCAL_REGS RECOMP_RETADDR=0u ${H_DEFINES})
  # The runtime's own C: warnings on, but not the ones its style trips.
  set_source_files_properties(${hle} "${rt}/cdda/cdda.c" PROPERTIES COMPILE_OPTIONS
    "-Wall;-Wno-unused-function;-Wno-unused-but-set-variable;-Wno-unused-variable;-Wno-missing-braces")

  find_package(PkgConfig REQUIRED)
  pkg_check_modules(PCRECOMP_HLE_SDL REQUIRED IMPORTED_TARGET sdl2 SDL2_ttf)
  pkg_check_modules(PCRECOMP_HLE_FFMPEG IMPORTED_TARGET libavformat libavcodec libswscale libswresample libavutil)
  target_link_libraries(${target} PRIVATE PkgConfig::PCRECOMP_HLE_SDL z pthread m)
  if(PCRECOMP_HLE_FFMPEG_FOUND)
    target_compile_definitions(${target} PRIVATE HLE_WITH_FFMPEG)
    target_link_libraries(${target} PRIVATE PkgConfig::PCRECOMP_HLE_FFMPEG)
  else()
    message(WARNING "pcrecomp: ffmpeg not found: ${target} builds without movies and Miles' codecs")
  endif()
  if(APPLE)
    target_link_options(${target} PRIVATE -Wl,-stack_size,0x4000000)
    target_link_libraries(${target} PRIVATE "-framework Metal" "-framework QuartzCore" "-framework AppKit")
  endif()   # Linux: the main stack is RLIMIT_STACK's (ulimit -s 65536 before a run)
  message(STATUS "pcrecomp: ${target}: win32hle host, guest memory at ${H_MEM_BASE}, ffmpeg ${PCRECOMP_HLE_FFMPEG_FOUND}")
endfunction()
