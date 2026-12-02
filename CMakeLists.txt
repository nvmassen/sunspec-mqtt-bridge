# 3.25 for FetchContent_Declare(... SYSTEM).
cmake_minimum_required(VERSION 3.25)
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
  # no-recover: by default UBSan prints a report and carries on, so the
  # test would still pass.
  add_compile_options(-fsanitize=${BRIDGE_SANITIZE} -fno-sanitize-recover=all
                      -fno-omit-frame-pointer)
  add_link_options(-fsanitize=${BRIDGE_SANITIZE} -fno-sanitize-recover=all)
endif()

# Warning flags as an interface target, so they apply to our code only and
# not to third-party code pulled in with FetchContent.
add_library(bridge_warnings INTERFACE)
target_compile_options(bridge_warnings INTERFACE
  -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wsign-conversion
  $<$<BOOL:${BRIDGE_WERROR}>:-Werror>)

find_package(PkgConfig REQUIRED)
pkg_check_modules(LIBMODBUS REQUIRED IMPORTED_TARGET libmodbus)
pkg_check_modules(ZSTD REQUIRED IMPORTED_TARGET libzstd)
# Recent protobuf ships a CMake package (it also pulls in Abseil); older
# distro builds, like Ubuntu 24.04's 3.21, only work with CMake's module.
find_package(Protobuf CONFIG QUIET)
if(NOT Protobuf_FOUND)
  find_package(Protobuf REQUIRED)
endif()
find_package(Threads REQUIRED)

include(FetchContent)
FetchContent_Declare(SQLiteCpp
  URL https://github.com/SRombauts/SQLiteCpp/archive/refs/tags/3.4.0.tar.gz
  URL_HASH SHA256=9910ad8bc0a821856bd6d9fa7cb0b457883108f2b803700256b451077ed6dc05
  DOWNLOAD_EXTRACT_TIMESTAMP TRUE
  SYSTEM)
# The system SQLite instead of the copy SQLiteCpp bundles; its lint and
# install steps are not ours to run.
set(SQLITECPP_INTERNAL_SQLITE OFF CACHE INTERNAL "")
set(SQLITECPP_RUN_CPPLINT OFF CACHE INTERNAL "")
set(SQLITECPP_RUN_CPPCHECK OFF CACHE INTERNAL "")
set(SQLITECPP_INSTALL OFF CACHE INTERNAL "")
# We never load extensions, and macOS's system SQLite is built without them.
set(SQLITE_OMIT_LOAD_EXTENSION ON CACHE INTERNAL "")
FetchContent_MakeAvailable(SQLiteCpp)

# Git, not a tarball: Paho C comes in as a submodule, which tarballs leave
# out. The commit is tag v1.6.0, and it pins the submodule to Paho C v1.3.16.
# SYSTEM: our warning flags are for our code, not for their headers.
FetchContent_Declare(PahoMqttCpp
  GIT_REPOSITORY https://github.com/eclipse-paho/paho.mqtt.cpp.git
  GIT_TAG c0b43a49d7b7e7b5e7009658ca22f19ac1112c83
  GIT_SUBMODULES externals/paho.mqtt.c
  SYSTEM)
# Static, without TLS: the broker is on the local network.
foreach(option PAHO_WITH_MQTT_C PAHO_BUILD_STATIC)
  set(${option} ON CACHE INTERNAL "")
endforeach()
foreach(option PAHO_BUILD_SHARED PAHO_WITH_SSL)
  set(${option} OFF CACHE INTERNAL "")
endforeach()
FetchContent_MakeAvailable(PahoMqttCpp)

FetchContent_Declare(CLI11
  URL https://github.com/CLIUtils/CLI11/archive/refs/tags/v2.7.2.tar.gz
  URL_HASH SHA256=46eef3101da70852ec7af026e09d485ccee81813331c8c6052d39344443b83da
  DOWNLOAD_EXTRACT_TIMESTAMP TRUE
  SYSTEM)
FetchContent_MakeAvailable(CLI11)

add_library(bridge_proto STATIC proto/reading.proto)
protobuf_generate(TARGET bridge_proto)
target_include_directories(bridge_proto SYSTEM PUBLIC ${CMAKE_CURRENT_BINARY_DIR})
target_link_libraries(bridge_proto PUBLIC protobuf::libprotobuf)

add_library(bridge_core STATIC
  src/bridge.cpp
  src/buffer.cpp
  src/guard_rails.cpp
  src/modbus_client.cpp
  src/mqtt_publisher.cpp
  src/payload.cpp
  src/sunspec.cpp)
target_include_directories(bridge_core PUBLIC src)
target_link_libraries(bridge_core
  PUBLIC Threads::Threads PkgConfig::LIBMODBUS SQLiteCpp PahoMqttCpp::paho-mqttpp3-static bridge_proto
  PRIVATE bridge_warnings PkgConfig::ZSTD)

add_library(bridge_sim STATIC
  sim/simulator.cpp)
target_include_directories(bridge_sim PUBLIC sim)
target_link_libraries(bridge_sim PUBLIC bridge_core Threads::Threads PRIVATE bridge_warnings)

add_executable(sunspec-mqtt-bridge src/main.cpp)
target_link_libraries(sunspec-mqtt-bridge PRIVATE bridge_core CLI11::CLI11 Threads::Threads bridge_warnings)

include(CTest)
if(BUILD_TESTING)
  add_subdirectory(tests)
endif()
