target_sources(
  bnio
  PRIVATE address.cpp
          local_endpoint.cpp
          tcp_endpoint.cpp)

if(BNIO_PLATFORM_LINUX OR BNIO_PLATFORM_BSD)
  target_sources(bnio PRIVATE dns.cpp socket_address.cpp socket_view.cpp)
endif()
