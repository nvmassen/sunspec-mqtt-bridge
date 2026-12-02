include(FetchContent)
FetchContent_Declare(googletest
  GIT_REPOSITORY https://github.com/google/googletest.git
  GIT_TAG v1.17.0
  GIT_SHALLOW TRUE)
FetchContent_MakeAvailable(googletest)

include(GoogleTest)

add_executable(unit_tests
  sunspec_test.cpp)
target_link_libraries(unit_tests PRIVATE bridge_core bridge_warnings GTest::gtest_main)
gtest_discover_tests(unit_tests)
