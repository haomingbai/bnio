function(bnio_add_basic_base_test name source)
  add_executable(bnio_basic_base_${name}_test ${source})
  target_link_libraries(bnio_basic_base_${name}_test PRIVATE bnio::bnio)
  bnio_add_gtest(bnio_basic_base_${name}_test bnio.basic.base.${name}
                 PROPERTIES LABELS "basic;base;${name}" ${ARGN})
endfunction()

bnio_add_basic_base_test(params params_test.cpp)
bnio_add_basic_base_test(completion_queue_entry
                         completion_queue_entry_test.cpp)
bnio_add_basic_base_test(submission_queue_entry
                         submission_queue_entry_test.cpp)
bnio_add_basic_base_test(probe probe_test.cpp)

bnio_add_basic_base_test(descriptor descriptor_test.cpp)

foreach(name IN ITEMS base bnio)
  bnio_add_header_test(base ${name} ${name}.h)
endforeach()
foreach(name IN ITEMS config descriptor socket)
  bnio_add_header_test(base ${name} base/${name}.h)
endforeach()
bnio_add_header_test(base wake_channel_dispatch base/wake_channel.h)
bnio_add_header_directory(base base/linux "")
