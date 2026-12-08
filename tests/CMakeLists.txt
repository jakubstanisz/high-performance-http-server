find_package(GTest REQUIRED)

add_executable(unit_tests smoke_test.cpp waker_test.cpp)
target_link_libraries(unit_tests PRIVATE nowyprojekcik_core nowy_build_flags GTest::gtest_main)

# SYSTEM: warningi z nagłówków GoogleTest nie zaśmiecają builda.
get_target_property(_gtest_inc GTest::gtest INTERFACE_INCLUDE_DIRECTORIES)
if(_gtest_inc)
    target_include_directories(unit_tests SYSTEM PRIVATE ${_gtest_inc})
endif()

include(GoogleTest)
gtest_discover_tests(unit_tests)
