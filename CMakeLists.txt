cmake_minimum_required(VERSION 3.16)
project(thps4_gba_recomp C)

set(CMAKE_C_STANDARD 11)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()
set(CMAKE_C_FLAGS_RELEASE "-O2")

find_package(SDL2 REQUIRED)

file(GLOB RUNTIME_SRC runtime/*.c)
file(GLOB GENERATED_SRC generated/*.c)

add_executable(thps4 ${RUNTIME_SRC} ${GENERATED_SRC})
target_include_directories(thps4 PRIVATE runtime ${SDL2_INCLUDE_DIRS})
target_link_libraries(thps4 PRIVATE ${SDL2_LIBRARIES} m)
target_compile_options(thps4 PRIVATE -Wall -Wno-unused-label -Wno-unused-variable -Wno-unused-but-set-variable -fno-strict-aliasing)
