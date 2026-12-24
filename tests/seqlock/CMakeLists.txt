add_executable(seqlock_test seqlock_test.cpp)

target_link_libraries(seqlock_test PRIVATE project_options)
target_link_libraries(seqlock_test PRIVATE project_features)
target_link_libraries(seqlock_test PRIVATE GTest::gtest_main)
target_link_libraries(seqlock_test PRIVATE cppc)

set_target_properties(seqlock_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")

gtest_discover_tests(
  seqlock_test DISCOVERY_TIMEOUT ${TEST_DISCOVERY_TIMEOUT}
  PROPERTIES
  TIMEOUT 120)
