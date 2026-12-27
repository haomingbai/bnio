find_package(Threads REQUIRED)

add_executable(bnio_single_conn_benchmark bnio_single_conn_benchmark.cpp)
target_link_libraries(bnio_single_conn_benchmark PRIVATE bnio::bnio
                                                         Threads::Threads)
bnio_set_project_warnings(bnio_single_conn_benchmark)

add_executable(asio_single_conn_benchmark asio_single_conn_benchmark.cpp)
target_compile_features(asio_single_conn_benchmark PRIVATE cxx_std_20)
target_compile_definitions(asio_single_conn_benchmark PRIVATE ASIO_STANDALONE)
target_link_libraries(asio_single_conn_benchmark PRIVATE asio::asio
                                                         Threads::Threads)
bnio_set_project_warnings(asio_single_conn_benchmark)

add_executable(single_conn_benchmark_client single_conn_benchmark_client.cpp)
target_compile_features(single_conn_benchmark_client PRIVATE cxx_std_20)
target_compile_definitions(single_conn_benchmark_client PRIVATE ASIO_STANDALONE)
target_link_libraries(single_conn_benchmark_client PRIVATE asio::asio
                                                           Threads::Threads)
bnio_set_project_warnings(single_conn_benchmark_client)
