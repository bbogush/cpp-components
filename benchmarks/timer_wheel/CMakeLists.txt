add_executable(timer_wheel_benchmark timer_wheel_benchmark.cpp)

target_link_libraries(timer_wheel_benchmark PRIVATE project_options)
target_link_libraries(timer_wheel_benchmark PRIVATE project_features)
target_link_libraries(timer_wheel_benchmark PRIVATE benchmark::benchmark)
target_link_libraries(timer_wheel_benchmark PRIVATE benchmark::benchmark_main)
target_link_libraries(timer_wheel_benchmark PRIVATE cppc)

set_target_properties(timer_wheel_benchmark PROPERTIES RUNTIME_OUTPUT_DIRECTORY
                                                       "${CMAKE_BINARY_DIR}")

set(PROJECT_BENCHMARK_EXECUTABLES
    ${PROJECT_BENCHMARK_EXECUTABLES} timer_wheel_benchmark
    PARENT_SCOPE)
