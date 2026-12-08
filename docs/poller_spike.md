# epoll-shim spike: wyniki

Źródło: `spikes/epoll_spike.cpp` (opcja CMake `HTTPD_BUILD_SPIKES`).
Środowisko: macOS (Apple Silicon), epoll-shim 0.0.20240608.

## Co zaobserwowano
Wszystkie sondy zgodne z semantyką Linuksa poza jedną: **edge-triggered (`EPOLLET`)**.

Scenariusz: do pipe'a trafiają 2 bajty, odczytujemy 1 bajt, sprawdzamy `epoll_wait`.

| | Linux | epoll-shim (macOS) |
|---|---|---|
| pierwszy `epoll_wait` | 1 zdarzenie | 1 zdarzenie |
| po częściowym `read` (dane zostały) | brak zdarzenia | **1 zdarzenie** |
| po nowym zapisie | 1 zdarzenie | 1 zdarzenie |

Shim zgłasza gotowość ponownie, mimo że nie przyszły nowe dane.

## Dlaczego tak jest (hipoteza, niezweryfikowana w kodzie shima)
epoll-shim jest zbudowany na kqueue, a semantyka krawędziowa kqueue (`EV_CLEAR`)
nie pokrywa się 1:1 z `EPOLLET`. Nie czytałem źródeł shima, więc to wyjaśnienie
jest przypuszczeniem; pewna jest sama obserwacja.

## Konsekwencje dla projektu
- **Startujemy z level-triggered.** LT zachowuje się tak samo na obu platformach
  (sonda C), więc poprawność nie zależy od kwirków shima.
- ET traktujemy jako optymalizację (commit `perf:`), włączaną dopiero po
  weryfikacji na Linuksie. Test na macOS niczego tu nie dowodzi: nadmiarowe
  wybudzenia ukrywałyby błąd „nie opróżniłem gniazda do EAGAIN", który na
  Linuksie zawiesza połączenie.
- Pozostałe sondy (EPOLLOUT, zamknięcie peera, MOD/DEL, accept, wybudzanie
  pipe'em) przeszły, więc `Poller` na epoll-shim jest wystarczający na start.

## Inne ustalenia
- `eventfd()` jest dostępny w epoll-shim. Używamy mimo to `pipe` jako `Waker`
  (decyzja projektowa: jedna ścieżka kodu na wszystkich platformach).
- Narzut cyklu write + `epoll_wait` + read: ok. 1,13 µs (Release, 1 wątek).
- Bufor `socketpair` (AF_UNIX) na macOS jest mały (8 KB); nie przekładać na TCP.
