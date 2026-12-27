find_package(Threads REQUIRED)

add_executable(bnio_udp_echo_benchmark bnio_udp_echo_benchmark.cpp)
target_link_libraries(bnio_udp_echo_benchmark PRIVATE bnio::bnio
                                                      Threads::Threads)
bnio_set_project_warnings(bnio_udp_echo_benchmark)

add_executable(asio_udp_echo_benchmark asio_udp_echo_benchmark.cpp)
target_compile_features(asio_udp_echo_benchmark PRIVATE cxx_std_20)
target_compile_definitions(asio_udp_echo_benchmark PRIVATE ASIO_STANDALONE)
target_link_libraries(asio_udp_echo_benchmark PRIVATE asio::asio
                                                      Threads::Threads)
bnio_set_project_warnings(asio_udp_echo_benchmark)

add_executable(udp_echo_benchmark_client udp_echo_benchmark_client.cpp)
target_compile_features(udp_echo_benchmark_client PRIVATE cxx_std_20)
target_compile_definitions(udp_echo_benchmark_client PRIVATE ASIO_STANDALONE)
target_link_libraries(udp_echo_benchmark_client PRIVATE asio::asio
                                                        Threads::Threads)
bnio_set_project_warnings(udp_echo_benchmark_client)
