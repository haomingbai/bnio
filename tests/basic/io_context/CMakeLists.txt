find_package(Threads REQUIRED)

function(bnio_add_basic_io_context_test name source)
  add_executable(bnio_basic_io_context_${name}_test ${source})
  target_link_libraries(bnio_basic_io_context_${name}_test PRIVATE bnio::bnio
                                                                Threads::Threads)
  bnio_add_gtest(bnio_basic_io_context_${name}_test bnio.basic.io_context.${name}
                 PROPERTIES LABELS "basic;io_context;${name}" ${ARGN})
endfunction()

bnio_add_basic_io_context_test(buffer buffer_test.cpp)
bnio_add_basic_io_context_test(transfer transfer_test.cpp)
bnio_add_basic_io_context_test(io_context_sender_concept
                               io_context_sender_concept_test.cpp)
if(BNIO_ENABLE_SSL)
  bnio_add_basic_io_context_test(ssl_concept ssl_concept_test.cpp)
  bnio_add_basic_io_context_test(ssl_callback_unit ssl_callback_unit_test.cpp)
  bnio_add_basic_io_context_test(ssl_handshake_pause
                                 ssl_handshake_pause_test.cpp)
  bnio_add_basic_io_context_test(ssl_handshake_retry_concept
                                 ssl_handshake_retry_concept_test.cpp)
  # The inline-terminal lifetime regression is only meaningful when the
  # use-after-free is actually detected, so this one target is instrumented with
  # AddressSanitizer. The operation lives in headers, so instrumenting the test
  # translation unit instruments the code under test too.
  bnio_add_basic_io_context_test(ssl_handshake_retry_lifetime
                                 ssl_handshake_retry_lifetime_test.cpp
                                 PROPERTIES TIMEOUT 20)
  if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang" AND NOT BNIO_ENABLE_TSAN)
    target_compile_options(
      bnio_basic_io_context_ssl_handshake_retry_lifetime_test
      PRIVATE -fsanitize=address -fno-omit-frame-pointer)
    target_link_options(
      bnio_basic_io_context_ssl_handshake_retry_lifetime_test
      PRIVATE -fsanitize=address)
  endif()
  bnio_add_basic_io_context_test(ssl_handshake_retry_noheap
                                 ssl_handshake_retry_noheap_test.cpp
                                 PROPERTIES TIMEOUT 20)
  # The allocation probe supplies every global new/delete overload. Clang's
  # static tsan_cxx archive defines the same symbols on Linux. Keep the core
  # TSan runtime and use the probe's replacements in this binary only.
  if(BNIO_ENABLE_TSAN AND CMAKE_CXX_COMPILER_ID STREQUAL "Clang" AND
     CMAKE_SYSTEM_NAME STREQUAL "Linux")
    target_link_options(bnio_basic_io_context_ssl_handshake_retry_noheap_test
                        PRIVATE -fno-sanitize-link-c++-runtime)
  endif()
  bnio_add_basic_io_context_test(ssl_handshake_retry_transport
                                 ssl_handshake_retry_transport_test.cpp
                                 PROPERTIES TIMEOUT 20)
  bnio_add_basic_io_context_test(ssl_handshake_retry_runtime
                                 ssl_handshake_retry_runtime_test.cpp
                                 PROPERTIES TIMEOUT 20)
  bnio_add_basic_io_context_test(ssl_transport ssl_transport_test.cpp)
endif()
bnio_add_basic_io_context_test(dns dns_test.cpp)
bnio_add_basic_io_context_test(timer_state timer_state_test.cpp)
bnio_add_basic_io_context_test(stop_state_api stop_state_api_test.cpp
                               PROPERTIES TIMEOUT 10)

foreach(name IN ITEMS buffer config export io_context io_context_cpo ip local tcp udp)
  bnio_add_header_test(io_context ${name} ${name}.h)
endforeach()
target_compile_definitions(bnio_basic_io_context_header_io_context_test
                           PRIVATE BNIO_HEADER_TEST_IO_CONTEXT)
foreach(directory IN ITEMS buffer config io_context io_context_cpo local tcp udp)
  bnio_add_header_directory(io_context ${directory} ${directory}_)
endforeach()
bnio_add_header_directory(io_context detail/posix/io_context "")
if(BNIO_PLATFORM_LINUX)
  bnio_add_header_directory(io_context detail/linux/io_context_native_io linux_)
endif()
if(BNIO_PLATFORM_BSD)
  bnio_add_header_directory(io_context detail/bsd/io_context_native_io bsd_)
endif()
bnio_add_header_test(io_context socket_sender detail/socket_sender.h)
if(BNIO_ENABLE_SSL)
  bnio_add_header_test(io_context ssl ssl.h)
  bnio_add_header_directory(io_context ssl ssl_)
endif()
