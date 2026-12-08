# Fuzz target parsera HTTP. Parser jest kompilowany BEZPOŚREDNIO do celu (nie przez
# httpd_core), żeby jego kod zawsze miał instrumentację ASan/UBSan, niezależnie od
# typu builda.
set(FUZZ_SOURCES http_parser_fuzz.cpp ${PROJECT_SOURCE_DIR}/src/http_parser.cpp)

option(HTTPD_USE_LIBFUZZER "Link libFuzzer instead of the standalone driver (needs clang with libFuzzer, e.g. Homebrew llvm)" OFF)

if(HTTPD_USE_LIBFUZZER)
    add_executable(http_parser_fuzz ${FUZZ_SOURCES})
    set(_fuzz_san -fsanitize=fuzzer,address,undefined)
else()
    add_executable(http_parser_fuzz ${FUZZ_SOURCES} standalone_driver.cpp)
    set(_fuzz_san -fsanitize=address,undefined)
endif()

target_include_directories(http_parser_fuzz PRIVATE ${PROJECT_SOURCE_DIR}/include)
target_compile_options(http_parser_fuzz PRIVATE -Wall -Wextra -Wpedantic ${_fuzz_san} -fno-omit-frame-pointer -O1 -g)
target_link_options(http_parser_fuzz PRIVATE ${_fuzz_san})

# Smoke w ctest: tylko dla sterownika standalone (libFuzzer zapisywałby nowe wejścia do korpusu).
if(NOT HTTPD_USE_LIBFUZZER)
    add_test(NAME fuzz_smoke
             COMMAND http_parser_fuzz ${CMAKE_CURRENT_SOURCE_DIR}/corpus -runs=50000 -seed=1)
    set_tests_properties(fuzz_smoke PROPERTIES TIMEOUT 120)
endif()
