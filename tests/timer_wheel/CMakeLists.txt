add_executable(timer_wheel_test timer_wheel_test.cpp)

target_link_libraries(timer_wheel_test PRIVATE project_options)
target_link_libraries(timer_wheel_test PRIVATE project_features)
target_link_libraries(timer_wheel_test PRIVATE GTest::gtest_main)
target_link_libraries(timer_wheel_test PRIVATE cppc)

set_target_properties(timer_wheel_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")

gtest_discover_tests(
  timer_wheel_test DISCOVERY_TIMEOUT ${TEST_DISCOVERY_TIMEOUT}
  PROPERTIES
  TIMEOUT 120)
