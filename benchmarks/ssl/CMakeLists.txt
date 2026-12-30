find_package(Threads REQUIRED)

add_executable(bnio_ssl_benchmark bnio_ssl_benchmark.cpp)
target_link_libraries(bnio_ssl_benchmark PRIVATE bnio::bnio OpenSSL::SSL
                                                 OpenSSL::Crypto
                                                 Threads::Threads)
bnio_set_project_warnings(bnio_ssl_benchmark)

add_executable(asio_ssl_benchmark asio_ssl_benchmark.cpp)
target_compile_features(asio_ssl_benchmark PRIVATE cxx_std_20)
target_compile_definitions(asio_ssl_benchmark PRIVATE ASIO_STANDALONE)
target_link_libraries(asio_ssl_benchmark PRIVATE asio::asio OpenSSL::SSL
                                                 OpenSSL::Crypto
                                                 Threads::Threads)
bnio_set_project_warnings(asio_ssl_benchmark)

add_executable(ssl_benchmark_client ssl_benchmark_client.cpp)
target_compile_features(ssl_benchmark_client PRIVATE cxx_std_20)
target_compile_definitions(ssl_benchmark_client PRIVATE ASIO_STANDALONE)
target_link_libraries(ssl_benchmark_client PRIVATE asio::asio OpenSSL::SSL
                                                   OpenSSL::Crypto
                                                   Threads::Threads)
bnio_set_project_warnings(ssl_benchmark_client)
