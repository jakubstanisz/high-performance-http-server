find_package(GTest REQUIRED)

add_executable(unit_tests smoke_test.cpp waker_test.cpp thread_pool_test.cpp http_parser_test.cpp connection_test.cpp poller_test.cpp server_test.cpp)
target_link_libraries(unit_tests PRIVATE httpd_core httpd_build_flags GTest::gtest_main)

# SYSTEM: warningi z nagłówków GoogleTest nie zaśmiecają builda.
get_target_property(_gtest_inc GTest::gtest INTERFACE_INCLUDE_DIRECTORIES)
if(_gtest_inc)
    target_include_directories(unit_tests SYSTEM PRIVATE ${_gtest_inc})
endif()

include(GoogleTest)
# TIMEOUT: zawieszony test (np. deadlock przy stop()) ma się wywalić, nie wisieć.
gtest_discover_tests(unit_tests PROPERTIES TIMEOUT 30)
