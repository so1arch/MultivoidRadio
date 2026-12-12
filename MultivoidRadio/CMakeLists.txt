cmake_minimum_required(VERSION 3.20)
project(MultivoidRadio CXX C)
set(CMAKE_CXX_STANDARD 20)
if(MSVC)
  add_compile_options(/utf-8)
endif()
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded")
include(FetchContent)
FetchContent_Declare(minhook GIT_REPOSITORY https://github.com/TsudaKageyu/minhook.git GIT_TAG master)
FetchContent_GetProperties(minhook)
if(NOT minhook_POPULATED)
  FetchContent_Populate(minhook)
endif()
add_library(main SHARED src/main.cpp
  ${minhook_SOURCE_DIR}/src/buffer.c ${minhook_SOURCE_DIR}/src/hook.c
  ${minhook_SOURCE_DIR}/src/trampoline.c ${minhook_SOURCE_DIR}/src/hde/hde64.c)
target_include_directories(main PRIVATE ${minhook_SOURCE_DIR}/include ${minhook_SOURCE_DIR}/src)
set_target_properties(main PROPERTIES OUTPUT_NAME main)

target_link_libraries(main PRIVATE winmm)

target_compile_definitions(main PRIVATE NOMINMAX)
