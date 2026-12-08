# httpd – wysokowydajny serwer HTTP/1.1 w C++20

Serwer HTTP/1.1 pisany od zera (projekt portfolio): wieloplexowane I/O (epoll, na macOS przez
epoll-shim), model acceptor + N workerów, parser zero-copy, backpressure i keep-alive.
Nacisk na poprawność i mierzalność: każdy element ma testy, sanitizery, a krytyczne miejsca
fuzzing i kontrolę mutacyjną.

```
$ ./build/httpd --port 8080 --workers 4
$ curl -i localhost:8080/
HTTP/1.1 200 OK
Content-Type: text/plain
Content-Length: 13
Connection: keep-alive

Hello, World!
```

## Architektura

```
            +-----------+  accept   round-robin   +----------------------------+
 klienci -> | acceptor  | --------> submit(fd) --> | Worker 0..N-1 (std::jthread) |
            | (Poller)  |  + Waker::wake()         |  Poller + Waker             |
            +-----------+                          |  map<fd, Connection>        |
                                                   +----------------------------+
```

- **Server** – gniazdo nasłuchujące, acceptor (wątek wołający `run()`), round-robin do workerów,
  zatrzymanie: `request_stop()` (async-signal-safe) / `stop()` (czeka na pełne zamknięcie).
- **Worker** – jedna pętla zdarzeń na wątek; połączenie należy do jednego workera od początku do
  końca, więc stan połączenia nie wymaga mutexów. Wybudzanie przez `Waker` (pipe, bez eventfd).
- **Connection** – stan gniazda: odczyt do rosnącego bufora (limit z parsera), `writev`
  nagłówków i body bez sklejania, backpressure (przy niewysłanej odpowiedzi nie czytamy), keep-alive,
  hook `on_timeout()` pod przyszły timing wheel.
- **HttpParser** – inkrementalny, zero-copy (`std::span<const char>` -> `std::string_view`),
  twarde limity (414/431/413), odrzuca niejednoznaczne żądania (CL + TE, duplikaty).
- **Poller** – cienka warstwa nad epoll (level-triggered), ta sama na Linuksie i macOS.

Routing: `Server::Handler = std::function<void(const Request&, Response&)>`; domyślny handler
zwraca `Hello, World!`.

## Budowanie i testy

```
brew install cmake epoll-shim googletest          # macOS
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug      # ASan + UBSan w Debug
cmake --build build && ctest --test-dir build
cmake -S . -B build-tsan -DCMAKE_BUILD_TYPE=Debug -DHTTPD_SANITIZE_THREAD=ON   # TSan
```

Opcjonalnie: `-DHTTPD_BUILD_FUZZ=ON` (fuzzing parsera, patrz `fuzz/README.md`) i
`-DHTTPD_BUILD_BENCH=ON` (mikrobenchmarki, wymaga Google Benchmark i buildu Release).

## Jak to weryfikowano

- ~100 testów jednostkowych i end-to-end (prawdziwy TCP na loopbacku, port efemeryczny),
  uruchamianych pod ASan/UBSan, TSan i w Release, z powtórzeniami pod kątem niestabilności.
- **Fuzzing parsera** z właściwością różnicową: wynik musi być taki sam przy podaniu żądania
  naraz, po 1 bajcie do rosnącego bufora i w dwóch kawałkach.
- **Kontrola mutacyjna**: kluczowe testy sprawdzono celowo wprowadzonymi błędami (np. kompaktowanie
  bufora przed wysłaniem odpowiedzi, brak backpressure, zły offset w `writev`, wyciek fd) i
  potwierdzono, że padają.

## Wyniki

Mikrobenchmark samego parsera (Release, Apple Silicon, jeden rdzeń; Google Benchmark):

| Przypadek | Wynik |
|---|---|
| Minimalny `GET` | 31 ns |
| `GET` jak z przeglądarki (10 nagłówków) | 340 ns (**~2,9 mln żądań/s** na rdzeń) |
| Koszt jednego nagłówka | ~25 ns |
| Podawanie po 1 bajcie, 8 -> 2048 nagłówków | stała przepustowość 181-189 MiB/s => **liniowo, O(n)** |

Parser zapamiętuje, dokąd już przeszukał, i waliduje nagłówki raz, więc klient wysyłający po
bajcie nie wymusza kosztu kwadratowego (zob. `bench/parser_bench.cpp`).

To liczby samego parsera. **Wyniki end-to-end serwera (`wrk`, 1/4/8 wątków) nie są jeszcze zmierzone.**

## Ograniczenia i dalsze prace (future work)

- **Sprawiedliwość pipeliningu:** jedno wywołanie obsługuje wszystkie żądania już zbuforowane
  (bufor jest ograniczony do ok. 1 MB). Klient wysyłający wiele malutkich żądań może na chwilę
  zająć worker. Do zrobienia: limit żądań na wywołanie + sygnalizacja „mam jeszcze pracę".
- **Timing wheel:** `Connection::on_timeout()` i `phase()` są gotowe, brakuje koła czasu w workerze
  (dziś bezczynne połączenia nie wygasają).
- **Chunked** (`Transfer-Encoding`) – odpowiada 501.
- **Edge-triggered:** celowo level-triggered. epoll-shim zachowuje się inaczej niż Linux przy
  ET (`docs/poller_spike.md`); ET dopiero jako optymalizacja po weryfikacji na Linuksie.
- **Linux:** kod jest przenośny (natywny epoll, `signal(SIGPIPE, SIG_IGN)` pod `#ifdef __linux__`),
  ale testowany wyłącznie na macOS.
- **Zamykanie:** `stop()` porzuca odpowiedzi w locie (brak „drain" połączeń).
- **Wyczerpanie deskryptorów (EMFILE):** acceptor robi krótką pauzę, zamiast odrzucać nadmiarowe połączenia.
- **Brak** TLS, HTTP/2, dekodowania procentowego ścieżki, obsługi `Expect: 100-continue`.
