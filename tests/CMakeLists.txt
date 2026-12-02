FetchContent_Declare(googletest
  GIT_REPOSITORY https://github.com/google/googletest.git
  GIT_TAG v1.17.0
  GIT_SHALLOW TRUE)
FetchContent_Declare(json
  URL https://github.com/nlohmann/json/releases/download/v3.12.0/json.tar.xz
  URL_HASH SHA256=42f6e95cad6ec532fd372391373363b62a14af6d771056dbfc86160e6dfff7aa
  DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
FetchContent_MakeAvailable(googletest json)

include(GoogleTest)

add_executable(unit_tests
  binary_test.cpp
  bridge_test.cpp
  buffer_test.cpp
  client_test.cpp
  guard_rails_test.cpp
  mqtt_publisher_test.cpp
  payload_test.cpp
  queue_test.cpp
  sunspec_test.cpp)
target_link_libraries(unit_tests PRIVATE
  bridge_sim bridge_warnings GTest::gtest_main nlohmann_json::nlohmann_json PkgConfig::ZSTD)
# The official SunSpec model files the decoding tests are checked against.
target_compile_definitions(unit_tests PRIVATE
  SUNSPEC_MODEL_DIR="${CMAKE_CURRENT_SOURCE_DIR}/data/sunspec")
# The publisher tests run a real broker; Homebrew puts it in sbin.
find_program(MOSQUITTO mosquitto PATHS /opt/homebrew/sbin /usr/local/sbin /usr/sbin REQUIRED)
target_compile_definitions(unit_tests PRIVATE MOSQUITTO_PATH="${MOSQUITTO}"
  BRIDGE_PATH="$<TARGET_FILE:sunspec-mqtt-bridge>"
  TLS_DIR="${CMAKE_CURRENT_SOURCE_DIR}/data/tls")
add_dependencies(unit_tests sunspec-mqtt-bridge)
# Only TSan reads it; see the file for why each entry is there.
gtest_discover_tests(unit_tests PROPERTIES
  ENVIRONMENT "TSAN_OPTIONS=suppressions='${CMAKE_CURRENT_SOURCE_DIR}/tsan.supp'")
