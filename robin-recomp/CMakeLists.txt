# =============================================================================
# Robin Hood: The Legend of Sherwood - static recompilation host (32-bit, MSVC x86)
#
#   py -3 tools/rebase.py && py -3 tools/catalog.py && py -3 run_lift.py
#   build.cmd                # vcvarsall amd64_x86 + CMake + Ninja -> build/robin.exe
#   build\robin.exe --run
# =============================================================================
cmake_minimum_required(VERSION 3.20)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
project(robin C)

if(NOT WIN32)
  # macOS (Apple silicon or Intel) and Linux: the same lifted C on pcrecomp's
  # win32hle, no Windows and no Wine. mac/port.c is the whole host
  # (pcrecomp/docs/MACOS.md):
  #   python3 -I ../pcrecomp/tools/macport/macport.py build .
  set(PCRECOMP "${CMAKE_SOURCE_DIR}/../pcrecomp" CACHE PATH "pcrecomp checkout")
  if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE RelWithDebInfo)
  endif()
  # Optimised: slower to compile, less of the processor in the game (measured in
  # Jagged Alliance 2). -DPCRECOMP_GEN_OPT=OFF for a quick build after a new lift.
  option(PCRECOMP_GEN_OPT "optimise the generated C" ON)
  include(${PCRECOMP}/cmake/pcrecomp_hle.cmake)
  pcrecomp_hle_executable(robin SOURCES mac/port.c)
  return()
endif()

if(NOT CMAKE_SIZEOF_VOID_P EQUAL 4)
  message(FATAL_ERROR "the host must be 32-bit: use build.cmd (vcvarsall amd64_x86)")
endif()
if(NOT MSVC)
  message(FATAL_ERROR "runtime/native32 is MSVC x86 inline assembly")
endif()
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE RelWithDebInfo)
endif()

set(PCRECOMP "${CMAKE_SOURCE_DIR}/../pcrecomp" CACHE PATH "pcrecomp checkout")
include(${PCRECOMP}/cmake/pcrecomp_gen.cmake)

add_executable(robin WIN32
  src/runtime/host.c
  ${PCRECOMP}/runtime/native32/native32.c
  ${PCRECOMP}/runtime/recomp32/image_loader.c
  ${PCRECOMP}/runtime/recomp32/recomp_trace.c
)
include(${PCRECOMP}/cmake/pcrecomp_present.cmake)
pcrecomp_present(robin)            # the window: 4:3, F11, the ini
pcrecomp_gen_sources(robin)        # /Od
target_include_directories(robin PRIVATE
  src/runtime src/recomp/gen ${PCRECOMP}/runtime ${PCRECOMP}/runtime/native32 ${PCRECOMP}/runtime/recomp32)
target_compile_definitions(robin PRIVATE RECOMP_RETADDR=0u _CRT_SECURE_NO_WARNINGS
                             RECOMP_FLAT_MEMORY RECOMP_LOCAL_REGS)
# Linked high and not relocatable, so the guest's 0x00400000 is free.
# /NXCOMPAT is load-bearing: a native call into guest code faults, and that
# fault is the callback trampoline.
# The Windows subsystem with main(): no console window when GOG or Explorer
# starts the installed game (host.c's log_setup finds somewhere to write).
target_link_options(robin PRIVATE /BASE:0x60000000 /FIXED:NO /DYNAMICBASE:NO
                         /NXCOMPAT /LARGEADDRESSAWARE /STACK:0x40000
                         /MANIFESTUAC:NO /MAP /ENTRY:mainCRTStartup)
set_source_files_properties(src/runtime/host.c PROPERTIES COMPILE_OPTIONS "/W3")
target_link_libraries(robin PRIVATE user32 gdi32 kernel32 winmm advapi32 ole32 dxguid dbghelp)

# The game's icon and version, from the original exe's resources (made by
# tools/resources.py), so the installed exe looks like the game's.
if(EXISTS "${CMAKE_SOURCE_DIR}/work/robin.rc")
  target_sources(robin PRIVATE "${CMAKE_SOURCE_DIR}/work/robin.rc")
endif()

option(ROBIN_TRACE "record a ring buffer of lifted function entries" OFF)
if(ROBIN_TRACE)
  target_compile_definitions(robin PRIVATE RECOMP_TRACE=1)
endif()
