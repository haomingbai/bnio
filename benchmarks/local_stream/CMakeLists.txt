find_package(Threads REQUIRED)

add_executable(bnio_local_stream_benchmark bnio_local_stream_benchmark.cpp)
target_link_libraries(bnio_local_stream_benchmark PRIVATE bnio::bnio
                                                          Threads::Threads)
bnio_set_project_warnings(bnio_local_stream_benchmark)

add_executable(asio_local_stream_benchmark asio_local_stream_benchmark.cpp)
target_compile_features(asio_local_stream_benchmark PRIVATE cxx_std_20)
target_compile_definitions(asio_local_stream_benchmark PRIVATE ASIO_STANDALONE)
target_link_libraries(asio_local_stream_benchmark PRIVATE asio::asio
                                                          Threads::Threads)
bnio_set_project_warnings(asio_local_stream_benchmark)

add_executable(local_stream_benchmark_client local_stream_benchmark_client.cpp)
target_compile_features(local_stream_benchmark_client PRIVATE cxx_std_20)
target_compile_definitions(local_stream_benchmark_client PRIVATE ASIO_STANDALONE)
target_link_libraries(local_stream_benchmark_client PRIVATE asio::asio
                                                            Threads::Threads)
bnio_set_project_warnings(local_stream_benchmark_client)
