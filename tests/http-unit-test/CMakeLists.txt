set(HTTP_UNIT_TEST_SRC
  "${CMAKE_CURRENT_SOURCE_DIR}/http_common_test.cpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/http_headers_test.cpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/http_test_helpers.hpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/http_client_test.cpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/http_server_test.cpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/http_integration_test.cpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/http_backoff_test.cpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/http_serialize_test.cpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/http_server_shutdown_test.cpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/http_client_shutdown_test.cpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/http_thread_pool_test.cpp"
)

add_executable(http-unit-test ${HTTP_UNIT_TEST_SRC})
target_link_libraries(http-unit-test PRIVATE GTest::GTest dss_http)

add_test(NAME http-unit-test COMMAND http-unit-test)
