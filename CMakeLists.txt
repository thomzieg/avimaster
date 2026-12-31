# Windows (Visual C++) and Linux (g++ 13 or later, also WSL), see CMakePresets.json.
# AVIMaster.sln / AVIMasterCL.vcxproj build the same sources without CMake.
cmake_minimum_required(VERSION 3.22)
if(POLICY CMP0141)
  cmake_policy(SET CMP0141 NEW) # CMAKE_MSVC_DEBUG_INFORMATION_FORMAT
endif()
project(avimaster LANGUAGES CXX)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

set(CMAKE_CXX_EXTENSIONS OFF)
find_package(Threads REQUIRED)

file(GLOB SOURCES CONFIGURE_DEPENDS "${CMAKE_SOURCE_DIR}/*.cpp" "${CMAKE_SOURCE_DIR}/*.h")
list(REMOVE_ITEM SOURCES "${CMAKE_SOURCE_DIR}/stdafx.h") # MFC, not used by the command line tool

add_executable(avimaster ${SOURCES})
target_link_libraries(avimaster PRIVATE Threads::Threads)

if(MSVC)
  enable_language(RC)
  target_sources(avimaster PRIVATE AVIMasterCL.rc)
  # as in AVIMasterCL.vcxproj
  set_target_properties(avimaster PROPERTIES
    OUTPUT_NAME AVIMasterCL
    MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
  target_compile_options(avimaster PRIVATE $<$<COMPILE_LANGUAGE:CXX>:/std:c++latest /utf-8 /EHsc /permissive- /MP>)
  target_compile_definitions(avimaster PRIVATE _CONSOLE WIN64 $<$<CONFIG:Debug>:_DEBUG>)
  target_link_options(avimaster PRIVATE /STACK:4194304)
else()
  target_compile_features(avimaster PRIVATE cxx_std_23)
  target_compile_definitions(avimaster PRIVATE _CONSOLE LINUX64 $<$<CONFIG:Debug>:_DEBUG>)
  target_compile_options(avimaster PRIVATE -w) # the warnings are checked with Visual C++
endif()
