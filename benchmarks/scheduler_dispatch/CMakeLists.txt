find_package(Threads REQUIRED)

add_executable(bnio_scheduler_dispatch_benchmark
               bnio_scheduler_dispatch_benchmark.cpp)
target_link_libraries(bnio_scheduler_dispatch_benchmark PRIVATE bnio::bnio
                                                                Threads::Threads)
bnio_set_project_warnings(bnio_scheduler_dispatch_benchmark)

add_executable(asio_scheduler_dispatch_benchmark
               asio_scheduler_dispatch_benchmark.cpp)
target_compile_features(asio_scheduler_dispatch_benchmark PRIVATE cxx_std_20)
target_compile_definitions(asio_scheduler_dispatch_benchmark PRIVATE
                                                               ASIO_STANDALONE)
target_link_libraries(asio_scheduler_dispatch_benchmark PRIVATE asio::asio
                                                                Threads::Threads)
bnio_set_project_warnings(asio_scheduler_dispatch_benchmark)
