add_executable(spsc_ring_test spsc_ring_test.cpp)

target_link_libraries(spsc_ring_test PRIVATE project_options)
target_link_libraries(spsc_ring_test PRIVATE project_features)
target_link_libraries(spsc_ring_test PRIVATE GTest::gtest_main)
target_link_libraries(spsc_ring_test PRIVATE cppc)

set_target_properties(spsc_ring_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")

gtest_discover_tests(
  spsc_ring_test DISCOVERY_TIMEOUT ${TEST_DISCOVERY_TIMEOUT}
  PROPERTIES
  TIMEOUT 120)
