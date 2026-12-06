cmake_minimum_required(VERSION 3.16)
project(thps4_gba_recomp C)

set(CMAKE_C_STANDARD 11)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()
set(CMAKE_C_FLAGS_RELEASE "-O2")

find_package(SDL2 REQUIRED)

file(GLOB RUNTIME_SRC runtime/*.c)
# THPS4_RUNTIME_ONLY builds the runtime without the generated code: everything runs on the
# interpreter, and the program contains no game code (safe to distribute).
option(THPS4_RUNTIME_ONLY "Build without generated/ (interpreter only)" OFF)
if(THPS4_RUNTIME_ONLY)
  set(GENERATED_SRC "")
else()
  file(GLOB GENERATED_SRC generated/*.c)
endif()

add_executable(thps4 ${RUNTIME_SRC} ${GENERATED_SRC})
target_include_directories(thps4 PRIVATE runtime ${SDL2_INCLUDE_DIRS})
target_link_libraries(thps4 PRIVATE ${SDL2_LIBRARIES} m)
target_compile_options(thps4 PRIVATE -Wall -Wno-unused-label -Wno-unused-variable -Wno-unused-but-set-variable -fno-strict-aliasing)
