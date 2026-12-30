# sdlarc: the Acorn Archimedes with SDL 3.
#
#   cmake -S . -B build -G Ninja && cmake --build build
#   build/sdlarc --help
#
# The Archimedes itself is esp32arc's (../esp32arc/components/archimedes,
# platform independent), the runtime sdlemu's (../sdlemu), the ARM2
# esp32emu's (../esp32emu): all four cloned side by side.
cmake_minimum_required(VERSION 3.21)
project(sdlarc C)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE RelWithDebInfo CACHE STRING "" FORCE)
endif()

set(ESP32ARC_DIR "${CMAKE_CURRENT_LIST_DIR}/../esp32arc" CACHE PATH "esp32arc checkout: the Archimedes")
if(NOT EXISTS "${ESP32ARC_DIR}/components/archimedes/include/arc.h")
    message(FATAL_ERROR "No esp32arc at ${ESP32ARC_DIR}: clone github.com/rlucencic/esp32arc beside sdlarc")
endif()

add_subdirectory("${CMAKE_CURRENT_LIST_DIR}/../sdlemu" sdlemu)

file(GLOB ARC_SOURCES CONFIGURE_DEPENDS "${ESP32ARC_DIR}/components/archimedes/*.c")
add_executable(sdlarc
    src/main.c
    src/settings.c
    src/rom_store.c
    ${ARC_SOURCES})
target_include_directories(sdlarc PRIVATE
    src
    "${ESP32ARC_DIR}/components/archimedes/include"
    "${ESP32ARC_DIR}/components/archimedes")
# The ARM2's pipeline: a store over the next two instructions leaves the old
# ones to run (Elite's protection counts on it); a compare a store, which the
# boards' build hasn't taken on yet
target_compile_definitions(sdlarc PRIVATE ARM2_PREFETCH)
# The ARM3 (the A5000's, the A440's upgrade): its cache and clocks in
# esp32emu's ARM2 core (the boards' build has none of it)
target_compile_definitions(sdlarc PRIVATE ARM2_ARM3)
# Acorn's SCSI expansion card in podule slot 0 (the A540's hard disc; the
# boards' build has no podules): esp32emu's WD33C93A and SCSI disc
target_compile_definitions(sdlarc PRIVATE ARC_PODULES ARC_RISCPC)
sdlemu_add_cores(sdlarc arm2 arm32 diskspace scsi wd33c93 usernet)
find_package(ZLIB)
if(ZLIB_FOUND)
    target_compile_definitions(sdlarc PRIVATE ARC_HAS_ZLIB)
    target_link_libraries(sdlarc PRIVATE ZLIB::ZLIB)
endif()
target_link_libraries(sdlarc PRIVATE sdlemu)
sdlemu_runtime_dlls(sdlarc)
sdlemu_warnings(sdlarc -Wno-unused-result)

install(TARGETS sdlarc)
