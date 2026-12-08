find_package(benchmark REQUIRED)

add_executable(parser_bench parser_bench.cpp)
target_link_libraries(parser_bench PRIVATE httpd_core benchmark::benchmark)
# Bez httpd_build_flags: benchmark ma mierzyć kod bez sanitizerów. Warningi dodajemy ręcznie.
target_compile_options(parser_bench PRIVATE -Wall -Wextra -Wpedantic)
