# Compile exactly one project header before GoogleTest in each translation unit.
function(bnio_add_header_test group name header)
  set(target bnio_basic_${group}_header_${name}_test)
  add_executable(${target} header_self_contained_test.cpp)
  # A string literal keeps predefined macros such as "linux" from expanding
  # inside the path when the preprocessor evaluates #include BNIO_HEADER_TEST_FILE.
  target_compile_definitions(${target} PRIVATE BNIO_HEADER_TEST_FILE="bnio/${header}")
  target_link_libraries(${target} PRIVATE bnio::bnio)
  bnio_add_gtest(${target} bnio.basic.${group}.header.${name})
endfunction()

function(bnio_add_header_directory group directory prefix)
  foreach(path IN LISTS BNIO_PUBLIC_HEADERS)
    file(RELATIVE_PATH header "${PROJECT_SOURCE_DIR}/include/bnio" "${path}")
    if(header MATCHES "^${directory}/(.+)[.]h$")
      string(REPLACE "/" "_" name "${prefix}${CMAKE_MATCH_1}")
      bnio_add_header_test(${group} ${name} ${header})
    endif()
  endforeach()
endfunction()

add_subdirectory(async_io)
add_subdirectory(common)

if(BNIO_PLATFORM_LINUX)
  add_subdirectory(base)
endif()

if(BNIO_PLATFORM_BSD)
  add_subdirectory(base_bsd)
endif()

if(BNIO_PLATFORM_LINUX OR BNIO_PLATFORM_BSD)
  add_subdirectory(io_context)
endif()
