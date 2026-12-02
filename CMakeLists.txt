cmake_minimum_required(VERSION 3.20)
project(sunspec_mqtt_bridge LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
# compile_commands.json, for clang-tidy.
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

option(BRIDGE_WERROR "Treat compiler warnings as errors" OFF)
set(BRIDGE_SANITIZE "" CACHE STRING "Sanitizers, e.g. 'address,undefined' or 'thread'")

if(BRIDGE_SANITIZE)
  # Applied to every target, GoogleTest included: mixing instrumented and
  # uninstrumented code gives false reports under TSan.
  add_compile_options(-fsanitize=${BRIDGE_SANITIZE} -fno-omit-frame-pointer)
  add_link_options(-fsanitize=${BRIDGE_SANITIZE})
endif()

# Warning flags as an interface target, so they apply to our code only and
# not to third-party code pulled in with FetchContent.
add_library(bridge_warnings INTERFACE)
target_compile_options(bridge_warnings INTERFACE
  -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wsign-conversion
  $<$<BOOL:${BRIDGE_WERROR}>:-Werror>)

find_package(PkgConfig REQUIRED)
pkg_check_modules(LIBMODBUS REQUIRED IMPORTED_TARGET libmodbus)
find_package(Threads REQUIRED)
find_package(SQLite3 REQUIRED)
# CMake 4.1 renamed the target; Ubuntu 24.04 ships CMake 3.28.
if(NOT TARGET SQLite3::SQLite3)
  add_library(SQLite3::SQLite3 ALIAS SQLite::SQLite3)
endif()

add_library(bridge_core STATIC
  src/buffer.cpp
  src/guard_rails.cpp
  src/modbus_client.cpp
  src/sunspec.cpp)
target_include_directories(bridge_core PUBLIC src)
target_link_libraries(bridge_core
  PUBLIC PkgConfig::LIBMODBUS
  PRIVATE SQLite3::SQLite3 bridge_warnings)

add_library(bridge_sim STATIC
  sim/simulator.cpp)
target_include_directories(bridge_sim PUBLIC sim)
target_link_libraries(bridge_sim PUBLIC bridge_core Threads::Threads PRIVATE bridge_warnings)

include(CTest)
if(BUILD_TESTING)
  add_subdirectory(tests)
endif()
