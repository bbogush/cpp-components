add_executable(csr_matrix_test csr_matrix_test.cpp)

target_link_libraries(csr_matrix_test PRIVATE project_options)
target_link_libraries(csr_matrix_test PRIVATE project_features)
target_link_libraries(csr_matrix_test PRIVATE GTest::gtest_main)
target_link_libraries(csr_matrix_test PRIVATE cppc)

set_target_properties(csr_matrix_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")

gtest_discover_tests(csr_matrix_test DISCOVERY_TIMEOUT ${TEST_DISCOVERY_TIMEOUT})
