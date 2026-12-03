# zazy as a CMake project.
#   standalone:   cmake -S . -B build && cmake --build build          -> build/zazy (the compiler), build/libzazy.a
#   inside the emulator (CMake):
#       add_subdirectory(third_party/zazy)                             # only the library is built, not the command line tool
#       target_link_libraries(emulator PRIVATE zazy::zazy)             # and #include "zazy/zazy.h"
cmake_minimum_required(VERSION 3.14)
project(zazy LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

find_package(Threads REQUIRED)

add_library(zazy STATIC src/Api.cpp src/Lexer/Lexer.cpp)
add_library(zazy::zazy ALIAS zazy)
target_include_directories(zazy PUBLIC  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/api>)   # what the host sees: zazy/zazy.h only
target_link_libraries(zazy PUBLIC Threads::Threads)
set_target_properties(zazy PROPERTIES POSITION_INDEPENDENT_CODE ON)

# the command line compiler, only when zazy is the top level project (or -DZAZY_BUILD_CLI=ON)
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
  set(_cli ON)
else()
  set(_cli OFF)
endif()
option(ZAZY_BUILD_CLI "build the zazy command line compiler" ${_cli})
if(ZAZY_BUILD_CLI)
  add_executable(zazy_cli src/Main.cpp)
  set_target_properties(zazy_cli PROPERTIES OUTPUT_NAME zazy)
  target_link_libraries(zazy_cli PRIVATE zazy)
  # bin/zazy finds ../share/zazy/lib/zazy.zh on its own
  install(TARGETS zazy_cli RUNTIME DESTINATION bin)
  install(DIRECTORY lib/ DESTINATION share/zazy/lib)
endif()
install(TARGETS zazy ARCHIVE DESTINATION lib)
install(DIRECTORY api/zazy DESTINATION include)
