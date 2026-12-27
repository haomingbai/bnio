add_executable(bnio_basic_common_manual_storage_test manual_storage_test.cpp)
target_link_libraries(bnio_basic_common_manual_storage_test PRIVATE bnio::bnio)
bnio_add_gtest(bnio_basic_common_manual_storage_test
               bnio.basic.common.manual_storage
               PROPERTIES LABELS "basic;common;manual_storage")

bnio_add_header_directory(common common "")
