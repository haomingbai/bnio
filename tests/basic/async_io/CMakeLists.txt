function(bnio_add_basic_async_io_test name source)
  add_executable(bnio_basic_async_io_${name}_test ${source})
  target_link_libraries(bnio_basic_async_io_${name}_test PRIVATE bnio::bnio)
  bnio_add_gtest(bnio_basic_async_io_${name}_test bnio.basic.async_io.${name}
                 PROPERTIES LABELS "basic;async_io;${name}" ${ARGN})
endfunction()

bnio_add_basic_async_io_test(address address_test.cpp)
bnio_add_basic_async_io_test(buffer_view buffer_view_test.cpp)
bnio_add_basic_async_io_test(cpu_batch cpu_batch_test.cpp)
bnio_add_basic_async_io_test(descriptor_view descriptor_view_test.cpp)
bnio_add_basic_async_io_test(dns_query dns_query_test.cpp)
bnio_add_basic_async_io_test(io_batch io_batch_test.cpp)
bnio_add_basic_async_io_test(local_endpoint local_endpoint_test.cpp)
bnio_add_basic_async_io_test(socket_view socket_view_test.cpp)
bnio_add_basic_async_io_test(tcp_endpoint tcp_endpoint_test.cpp)
bnio_add_basic_async_io_test(time time_test.cpp)
bnio_add_basic_async_io_test(kqueue_tail kqueue_tail_test.cpp)
if(BNIO_PLATFORM_LINUX)
  bnio_add_basic_async_io_test(io_uring_operation_traits
                               io_uring_operation_traits_test.cpp)
  bnio_add_basic_async_io_test(io_uring_raw_request_operation
                               io_uring_raw_request_operation_test.cpp)
  bnio_add_basic_async_io_test(linux_socket_address
                               linux_socket_address_test.cpp)
  bnio_add_basic_async_io_test(linux_local_socket_address
                               linux_local_socket_address_test.cpp)
endif()
if(BNIO_PLATFORM_BSD)
  bnio_add_basic_async_io_test(bsd_local_socket_address
                               bsd_local_socket_address_test.cpp)
  bnio_add_basic_async_io_test(kqueue_helper kqueue_helper_test.cpp)
  bnio_add_basic_async_io_test(kqueue_operation_traits
                               kqueue_operation_traits_test.cpp)
  bnio_add_basic_async_io_test(bsd_socket_address bsd_socket_address_test.cpp)
endif()

if(BNIO_PLATFORM_LINUX OR BNIO_PLATFORM_BSD)
  bnio_add_basic_async_io_test(request_operation request_operation_test.cpp)
endif()

bnio_add_header_test(async_io async_io async_io.h)
foreach(name IN ITEMS address buffer_view config descriptor_view dns
                      random_access_file socket_view stop_transition
                      tcp_endpoint time)
  bnio_add_header_test(async_io ${name} async_io/${name}.h)
endforeach()
bnio_add_header_directory(async_io async_io/detail "")
foreach(directory IN ITEMS dns ip local)
  bnio_add_header_directory(async_io async_io/${directory} ${directory}_)
endforeach()

function(bnio_add_backend_headers platform backend)
  set(root async_io/${platform})
  foreach(name IN ITEMS ${backend}_context ${backend}_context_base
                        ${backend}_operations socket_address)
    bnio_add_header_test(async_io ${platform}_${name} ${root}/${name}.h)
  endforeach()
  foreach(directory IN ITEMS detail ${backend}_context_base ${backend}_operations)
    bnio_add_header_directory(async_io ${root}/${directory} ${platform}_)
  endforeach()
endfunction()

if(BNIO_PLATFORM_LINUX)
  bnio_add_backend_headers(linux io_uring)
endif()
if(BNIO_PLATFORM_BSD)
  bnio_add_backend_headers(bsd kqueue)
  bnio_add_header_test(async_io bsd_kqueue_helper async_io/bsd/kqueue_helper.h)
endif()
