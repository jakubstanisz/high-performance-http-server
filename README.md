# NowyProjekcik – wysokowydajny serwer HTTP/1.1 w C++20

Projekt portfolio: serwer HTTP/1.1 oparty o wieloplexowane I/O (epoll / kqueue),
pisany od zera z naciskiem na wydajność, poprawność i mierzalność.

## Cel
- Pokazać świadome projektowanie serwera sieciowego: model wątkowy, parser, buforowanie, keep-alive.
- Każdą decyzję weryfikować testami, sanitizerami (ASan/UBSan) i pomiarami.

## Stack
- C++20 (`std::jthread`, `std::stop_token`, `std::span`)
- CMake, Clang/GCC
- macOS (Apple Silicon): epoll-shim lub kqueue; Linux: natywny epoll
- Testy: GoogleTest lub Catch2 (do ustalenia w planie architektury)

## Planowane benchmarki
- `wrk` lub własny klient w Pythonie
- Pomiary dla 1 / 4 / 8 wątków roboczych: req/s, opóźnienia p50/p99
- Wyniki zostaną dodane do tego pliku

## Status
Wczesny etap – inicjalizacja repozytorium i planowanie architektury.
