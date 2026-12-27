add_executable(bnio_basic_base_bsd_descriptor_test ../base/descriptor_test.cpp)
target_link_libraries(bnio_basic_base_bsd_descriptor_test PRIVATE bnio::bnio)
bnio_add_gtest(bnio_basic_base_bsd_descriptor_test bnio.basic.base_bsd.descriptor
               PROPERTIES LABELS "basic;base_bsd;descriptor")

foreach(name IN ITEMS base bnio)
  bnio_add_header_test(base_bsd ${name} ${name}.h)
endforeach()
foreach(name IN ITEMS config descriptor socket)
  bnio_add_header_test(base_bsd ${name} base/${name}.h)
endforeach()
bnio_add_header_test(base_bsd wake_channel_dispatch base/wake_channel.h)
bnio_add_header_directory(base_bsd base/bsd "")
