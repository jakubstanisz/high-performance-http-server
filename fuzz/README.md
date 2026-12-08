# Fuzzing parsera HTTP

Cel: `fuzz/http_parser_fuzz.cpp` (`LLVMFuzzerTestOneInput`). Oprócz szukania crashy/UB sprawdza
właściwość różnicową: wynik parsowania naraz == po 1 bajcie (rosnący bufor) == w dwóch kawałkach.

## Szybki smoke (dowolny kompilator, np. Apple Clang)
    cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug -DHTTPD_BUILD_FUZZ=ON
    cmake --build build --target http_parser_fuzz
    ./build/fuzz/http_parser_fuzz fuzz/corpus -runs=1000000 -seed=42

To sterownik z losowymi mutacjami, NIE fuzzer sterowany pokryciem.

## Prawdziwy libFuzzer (potrzebny clang z runtime'em libFuzzer, np. `brew install llvm`)
    cmake -S . -B build-fuzz -DCMAKE_BUILD_TYPE=Debug -DHTTPD_BUILD_FUZZ=ON -DHTTPD_USE_LIBFUZZER=ON \
          -DCMAKE_CXX_COMPILER=/opt/homebrew/opt/llvm/bin/clang++
    cmake --build build-fuzz --target http_parser_fuzz
    mkdir -p /tmp/httpd-corpus
    ./build-fuzz/fuzz/http_parser_fuzz /tmp/httpd-corpus fuzz/corpus -max_total_time=60 -max_len=4096

Pierwszy katalog dostaje nowe wejścia, nie wpisuj tam `fuzz/corpus` (ziarna są w git).
Znalezione crashe odtwarzasz: `./http_parser_fuzz crash-<hash>`.
