include(FetchContent)

FetchContent_Declare(
  googletest
  URL https://github.com/google/googletest/archive/refs/tags/v1.17.0.zip
  URL_HASH SHA256=40d4ec942217dcc84a9ebe2a68584ada7d4a33a8ee958755763278ea1c5e18ff
  DOWNLOAD_EXTRACT_TIMESTAMP TRUE)

FetchContent_MakeAvailable(googletest)

include(GoogleTest)

# Discovery runs each test binary at build time, under Valgrind in the memcheck preset. Starting a
# large binary under Valgrind can take more than the default 5 s on a busy machine.
set(TEST_DISCOVERY_TIMEOUT 10)

add_subdirectory(executor)
add_subdirectory(timer)
add_subdirectory(fixed_ring_buffer)
add_subdirectory(timer_wheel)
add_subdirectory(seqlock)
add_subdirectory(spsc_ring)
add_subdirectory(csr_matrix)
add_subdirectory(secure_websocket_client)
add_subdirectory(https_client)
add_subdirectory(https_client_async)
add_subdirectory(https_multiplex_client)
add_subdirectory(logger)
