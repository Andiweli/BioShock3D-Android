cmake_minimum_required(VERSION 3.18.1)
project(brewport C ASM)

set(CMAKE_C_STANDARD 99)

add_library(brewport SHARED
    brew/cpu.c
    brew/rt_core.c
    brew/rt_fault.c
    brew/rt_native_arm.S
    brew/helper.c
    brew/shell.c
    brew/display.c
    brew/files.c
    brew/heap.c
    brew/image.c
    brew/png.c
    brew/sound.c
    android/jni_main.c
)

# The version code is passed from app/build.gradle. A new value changes the
# compiler command line, which forces a complete rebuild of the native part.
if(NOT DEFINED BREW_VERSION_CODE)
    set(BREW_VERSION_CODE 0)
endif()
target_compile_definitions(brewport PRIVATE BREW_VERSION_CODE=${BREW_VERSION_CODE})

target_compile_options(brewport PRIVATE -O2 -fno-strict-aliasing -Wall -Wno-unused-function)
target_link_libraries(brewport android log z m)
