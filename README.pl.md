[English](README.md) | [Polski](README.pl.md)

# httpd

Serwer HTTP/1.1 napisany w C++20. Używa `epoll` (na macOS przez `epoll-shim`) z jedną pętlą zdarzeń na wątek roboczy, inkrementalnego parsera żądań bez kopiowania danych oraz `writev` do wysyłania odpowiedzi.

![CI](https://github.com/jakubstanisz/high-performance-http-server/actions/workflows/ci.yml/badge.svg)
![C++20](https://img.shields.io/badge/C++-20-blue)
![CMake](https://img.shields.io/badge/CMake-3.25+-green)
![Platform](https://img.shields.io/badge/Platform-macOS%20%28tested%29%20%7C%20Linux%20%28tested%29-lightgrey)
![License](https://img.shields.io/badge/License-MIT-yellow)
![Docker](https://img.shields.io/badge/Docker-supported-2496ED?logo=docker&logoColor=white)

```console
$ ./build/httpd --port 8080 --workers 4
httpd: listening on 0.0.0.0:8080 with 4 worker(s)

$ curl -i localhost:8080/
HTTP/1.1 200 OK
Content-Type: text/plain
Content-Length: 13
Connection: keep-alive

Hello, World!
```

Domyślnie serwer odpowiada stałym tekstem `Hello, World!`. Routing realizuje się przez przekazanie do `Server` handlera typu `std::function<void(const Request&, Response&)>`.

Projekt jest ćwiczeniem w poprawnym zrealizowaniu i sprawdzeniu trudnych elementów serwera sieciowego, a nie produkcyjnym serwerem WWW. Nie ma TLS, HTTP/2 ani kodowania chunked (zob. [Dalsze prace](#dalsze-prace)).

## Najważniejsze rozwiązania architektoniczne

**Poller i Waker.** `Poller` to cienka nakładka na `epoll`, w trybie level-triggered, z własną, niezależną od backendu maską zdarzeń. Na macOS działa na `epoll-shim`, który implementuje API `epoll` na `kqueue`. Program sondujący (`spikes/epoll_spike.cpp`, wyniki w [`docs/poller_spike.md`](docs/poller_spike.md)) wykazał, że `epoll-shim` zgłasza ponownie gotowość w trybie edge-triggered po częściowym odczycie, czego Linux nie robi. Dlatego serwer jest level-triggered, a tryb edge-triggered zostaje jako późniejsza optymalizacja do zweryfikowania na Linuksie. `Waker` budzi wątek zablokowany w `Poller::wait` i jest zbudowany na nieblokującym pipe, więc na każdej platformie jest jedna ścieżka kodu (`epoll-shim` udostępnia `eventfd`, ale wybrano pipe dla jednolitości).

**Model wątkowy.** Wątek wołający `Server::run()` jest acceptorem i ma własny `Poller`. Przekazuje zaakceptowane deskryptory metodą round-robin do N obiektów `Worker`. Każdy `Worker` to `std::jthread` z własnym `Poller`em, własnym `Waker`em i mapą należących do niego połączeń, więc stanu połączenia dotyka tylko jeden wątek i nie potrzeba blokad. Przekazanie odbywa się przez kolejkę chronioną mutexem i `Waker::wake()`; własność deskryptora przechodzi na workera w `submit()`, a worker, który już się zatrzymał, zamyka deskryptor zamiast go zgubić. Zamykanie wykorzystuje `std::stop_token` i `Waker`. `Server::request_stop()` składa się z zapisu atomowego i `write(2)`, więc można je wywołać z handlera sygnału.

**Parser bez kopiowania, o koszcie O(n).** `HttpParser` przyjmuje `std::span<const char>` i udostępnia metodę, cel, nagłówki i body jako `std::string_view` wskazujące w bufor połączenia. Jest inkrementalny: pamięta, dokąd przeszukał bufor w poszukiwaniu końca request line i końca nagłówków, a nagłówki waliduje jeden raz. Podawanie żądania po jednym bajcie kosztuje więc O(n), a nie O(n^2); mierzy to benchmark poniżej. Widoki powstają dopiero, gdy żądanie jest kompletne, dlatego wywołujący może realokować swój bufor między wywołaniami. Limity są egzekwowane od razu po przekroczeniu, a nie po zbuforowaniu danych: request line 8 KB (414), 100 nagłówków lub 32 KB nagłówków (431), body 1 MB (413). Niejednoznaczne żądania są odrzucane: `Content-Length` razem z `Transfer-Encoding`, zdublowane `Content-Length` lub `Host`, białe znaki przed dwukropkiem, przestarzałe składanie linii, goły LF i znaki sterujące.

**Wysyłanie przez `writev`.** `Connection` wysyła nagłówki odpowiedzi i body jednym wywołaniem `writev` z dwóch osobnych buforów, bez kopiowania ich do jednego. Body może być widokiem na dane statyczne, a nawet na bufor żądania.

**Backpressure.** Gdy gniazdo nie przyjmuje całej odpowiedzi, `Connection` zapisuje offset, przełącza zainteresowanie pollera z odczytu na zapis i nie czyta z tego gniazda, dopóki odpowiedź nie zostanie wysłana. Żądania zbuforowane już w chwili zakończenia odpowiedzi (pipelining) są przetwarzane ze ścieżki zapisu, ponieważ gniazdo jest puste, a poller level-triggered niczego nie zgłosi.

**Czas życia bufora.** Bufor odczytu jest kompaktowany wyłącznie w punkcie bezczynności: poprzednia odpowiedź jest w całości wysłana, a parser jest w stanie początkowym. Do tego momentu widoki na żądanie pozostają ważne, co pozwala handlerowi zwrócić jako odpowiedź widok na body żądania bez kopiowania. Duży bezczynny bufor jest zwalniany po obsłużeniu żądania.

## Architektura

```mermaid
flowchart LR
    clients(["Klienci"]) -->|TCP connect| acceptor

    subgraph srv ["Server"]
        acceptor["Acceptor<br/>Poller + gniazdo nasłuchujące"]

        subgraph w0 ["Worker 0 - std::jthread"]
            poll0["Poller<br/>epoll lub epoll-shim"] --> conn0["Connection<br/>bufor odczytu, writev, keep-alive"]
            conn0 --> parser0["HttpParser<br/>bez kopiowania, limity"]
            parser0 --> handler0["Handler<br/>Request na Response"]
        end

        subgraph wn ["Worker N-1 - std::jthread"]
            pollN["Poller"] --> connN["Connection"]
            connN --> parserN["HttpParser"]
            parserN --> handlerN["Handler"]
        end

        acceptor -->|"fd, round-robin<br/>kolejka + Waker wake"| poll0
        acceptor -->|"fd, round-robin<br/>kolejka + Waker wake"| pollN
    end
```

| Komponent | Odpowiedzialność |
|---|---|
| `Server` | Gniazdo nasłuchujące, pętla acceptora, przekazywanie round-robin, zamykanie. |
| `Worker` | Jedna pętla zdarzeń na wątek; przejmuje nowe deskryptory, rozdziela zdarzenia do połączeń, aktualizuje zainteresowanie pollera. |
| `Connection` | Jedno gniazdo: bufor odczytu, zapis przez `writev`, backpressure, keep-alive, hook `on_timeout()`. |
| `HttpParser` | Inkrementalny parser żądań bez kopiowania, z limitami. |
| `Poller`, `Waker` | Nakładka na `epoll` i wybudzanie przez pipe. |
| `ThreadPool` | Ogólna pula zadań (`std::jthread`) do pracy poza pętlą I/O; sama pętla serwera jej nie używa. |

## Wydajność

Przepustowość end-to-end zmierzona `wrk`, przy zmiennej liczbie workerów serwera:

| Workery serwera | Żądań/s (średnia z 3 przebiegów) | min - max | Opóźnienie p99 (średnia) |
|---:|---:|---:|---:|
| 1 | 241 847 | 239 611 - 245 655 | 0,46 ms |
| 2 | 193 483 | 192 785 - 194 016 | 0,63 ms |
| 4 | 182 775 | 182 068 - 183 821 | 0,42 ms |

![Przepustowość a liczba workerów serwera](docs/performance.png)

Konfiguracja: Apple M5 (4 rdzenie wydajnościowe i 6 energooszczędnych), macOS, build Release, Apple clang 21. `wrk` 4.2.0 z 4 wątkami i 64 połączeniami keep-alive, 10 s na przebieg po 3 s rozgrzewki, stała 13-bajtowa odpowiedź, loopback, `wrk` i serwer na tej samej maszynie. We wszystkich przebiegach brak błędów gniazd i odpowiedzi innych niż 2xx. Liczby z poszczególnych przebiegów są w [`docs/performance.csv`](docs/performance.csv); pomiar odtwarza `bench/run_wrk.sh`.

### Ograniczenie: te liczby nie pokazują skalowania na wielu rdzeniach

Przepustowość spadała po dodaniu workerów, więc ten benchmark nie dowodzi skalowania. Przyczyna została zbadana przed publikacją liczb:

- Jeden worker nie jest nasycony. Zużywa około 0,85 rdzenia na około 240 tys. żądań/s, czyli około 3,5 mikrosekundy CPU na żądanie.
- Przy 4 workerach `httpd` zużywa około 330% CPU zamiast 87%, a `wrk` 344% zamiast 212%, żeby obsłużyć mniej żądań. To około 5 razy więcej CPU na żądanie dla `httpd` (od około 3,6 do 18 mikrosekund).
- Profil próbkowania czasu rzeczywistego serwera z 4 workerami (wraz z oczekiwaniem w stanie bezczynności) umieszcza prawie wszystkie próbki w `read`, `writev`, `kevent` i `poll`, a prawie żadnych w przestrzeni użytkownika. Nie widać rywalizacji o blokady ani gorącego miejsca w tym kodzie ani w `epoll-shim`.
- `kernel_task` zajmuje około jednego rdzenia (94-101%) zarówno przy 1, jak i przy 4 workerach. Pojedynczy wątek `wrk` przy jednym workerze osiąga już około 250 tys. żądań/s, a zwiększenie liczby połączeń do 1024 nie zmienia obrazu.

Najbardziej prawdopodobne wyjaśnienie: czynnikiem ograniczającym jest ścieżka loopback w macOS, współdzielona przez klienta i serwer na jednej maszynie, a dodatkowe wątki serwera zwiększają rywalizację o blokady w jądrze. To wniosek z dowodów pośrednich, a nie wykazana przyczyna. Liczby uzasadniają jedno: pojedynczy worker utrzymuje około 240 tys. żądań/s przy p99 poniżej 0,5 ms i w tej konfiguracji nie jest wąskim gardłem. Liczby dotyczące skalowania wymagają maszyny z Linuksem i generatora obciążenia na osobnym hoście, czego nie zrobiono.

### Mikrobenchmark parsera

Google Benchmark, build Release, jeden rdzeń:

| Przypadek | Wynik |
|---|---|
| Minimalny `GET` | 31 ns |
| `GET` jak z przeglądarki, 10 nagłówków | 340 ns (około 2,9 mln żądań/s) |
| Koszt jednego nagłówka | około 25 ns |
| Po jednym bajcie, od 8 do 2048 nagłówków | 181-189 MiB/s, stałe (czas całkowity liniowy) |

## Budowanie i uruchamianie

### macOS

```bash
brew install cmake epoll-shim googletest      # wrk opcjonalnie: brew install wrk
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug  # Debug włącza ASan i UBSan
cmake --build build
ctest --test-dir build                        # 99 testów
./build/httpd --port 8080 --workers 4
```

CMake znajduje `epoll-shim` przez pakiet konfiguracyjny instalowany przez Homebrew; `pkg-config` nie jest potrzebny.

### Linux (zweryfikowane w CI)

```bash
sudo apt install build-essential cmake libgtest-dev   # nazwy pakietów dla Debiana/Ubuntu
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build && ctest --test-dir build
./build/httpd --port 8080 --workers 4
```

Workflow w [`.github/workflows/ci.yml`](.github/workflows/ci.yml) buduje i testuje projekt na Ubuntu z GCC przy każdym pushu i pull requeście do `main`: build Release z pełnym zestawem testów oraz buildy Debug z ASan + UBSan i z TSan. Kod używa przenośnego API `epoll` i ignoruje `SIGPIPE` pod `#ifdef __linux__`.

### Inne cele i opcje

```bash
cmake -S . -B build-tsan -DCMAKE_BUILD_TYPE=Debug -DHTTPD_SANITIZE_THREAD=ON   # TSan zamiast ASan/UBSan
cmake -S . -B build-rel -DCMAKE_BUILD_TYPE=Release -DHTTPD_BUILD_BENCH=ON      # benchmark parsera (wymaga Google Benchmark)
cmake -S . -B build-fuzz -DHTTPD_BUILD_FUZZ=ON                                 # cel fuzzingu, zob. fuzz/README.md
bench/run_wrk.sh && python3 bench/plot_results.py                              # benchmark end-to-end i wykres
./build/httpd --help                                                           # --port N --workers N --bind ADDR
```

## Docker

Serwer można uruchomić w kontenerze, bez instalowania kompilatora ani zależności:

```bash
docker compose up --build -d
```

Serwer jest wtedy dostępny pod adresem <http://localhost:8080>.

```bash
curl -i http://localhost:8080/
docker compose logs
docker compose down      # zatrzymuje serwer (czyste zamknięcie po SIGTERM)
```

Starsze instalacje, które mają jeszcze samodzielny program `docker-compose`, używają tych samych argumentów: `docker-compose up --build -d`.

Bez Compose i z innymi argumentami:

```bash
docker build -t httpd .
docker run --rm -p 8080:8080 httpd
docker run --rm -p 9000:9000 httpd --port 9000 --workers 8
```

[`Dockerfile`](Dockerfile) jest wieloetapowy. Etap budujący kompiluje wersję Release bez testów na Ubuntu 24.04; obraz końcowy to również Ubuntu 24.04 i zawiera wyłącznie binarkę `httpd`, uruchamianą jako użytkownik bez uprawnień i jako PID 1 w formie exec, więc `docker stop` zamyka ją czysto. Obraz uruchomieniowy to celowo Ubuntu, a nie `debian:bookworm-slim`: binarka zbudowana z glibc 2.39 odwołuje się do symboli glibc 2.38 i nie uruchomi się na glibc 2.36 z Bookworma. Obraz jest budowany dla architektury hosta. CI buduje obraz i sprawdza go smoke testem przy każdym pushu.

## Weryfikacja

- **Testy.** 99 testów GoogleTest: testy jednostkowe każdego komponentu oraz testy end-to-end przez prawdziwy TCP na loopbacku (keep-alive, `Connection: close`, pipelining, żądania rozbite na segmenty, odpowiedź 4 MiB do wolnego odbiorcy, nagłe rozłączenia, kontrola wycieku deskryptorów, zamykanie).
- **Sanitizery.** Zestaw testów uruchamiano pod ASan i UBSan (domyślnie w Debug), pod TSan oraz w buildzie Release, lokalnie na macOS i na Linuksie w CI. Testy wrażliwe na współbieżność powtarzano też wielokrotnie na macOS w poszukiwaniu niestabilności.
- **Fuzzing.** Parser ma cel libFuzzera (oraz prosty sterownik mutacyjny dla kompilatorów bez libFuzzera, takich jak Apple clang). Poza awariami sprawdza własność różnicową: wynik musi być identyczny, gdy żądanie przychodzi w jednym kawałku, po jednym bajcie do realokowanego bufora albo w dwóch częściach. Dotychczasowe uruchomienia: 1,76 mln wykonań libFuzzera (45 s) i 1 mln mutacji sterownika standalone, bez naruszeń.
- **Testowanie mutacyjne, wykonane ręcznie.** Nie użyto frameworka do testowania mutacyjnego. Defekty wprowadzano celowo (kompaktowanie bufora przed wysłaniem odpowiedzi, usunięcie backpressure, zły offset w `writev`, wyciek deskryptora, brak wybudzenia workerów przy zatrzymaniu i inne), aby potwierdzić, że testy je wykrywają. W ten sposób znaleziono jeden zbyt słaby test, sprawdzenie czasu zamykania, który zaostrzono.

Czego to nie obejmuje: Linux jest pokryty wyłącznie przez workflow CI (Ubuntu, GCC, x86-64), bez benchmarku na Linuksie; sesje fuzzingu są krótkie i wykonano je na macOS; nie ma testu stabilności w długim czasie; a benchmarki pochodzą z jednej maszyny.

## Praca z asystą AI

Projekt powstał z udziałem agenta AI (Claude, uruchamianego z CLion) w roli programisty w parze. Architekturę i zakres wyznaczył autor: model wątkowy, `epoll-shim` za interfejsem `Poller`, tryb level-triggered, `Waker` oparty na pipe, to, czego świadomie nie robić. Agent proponował plan, implementował go małymi krokami i zgłaszał problemy; autor akceptował lub zmieniał każdy krok przed następnym. Pliki napisane przez agenta mają w nagłówku komentarz o tym, wraz z informacją, jak je zweryfikowano. Poprawność sprawdzają wymienione wyżej narzędzia (testy, sanitizery, fuzzing, wprowadzane celowo defekty), a ich wyniki przeglądał autor; własnych deklaracji agenta nie traktowano jako dowodu.

## Dalsze prace

- **Kodowanie chunked.** `Transfer-Encoding` jest na razie odrzucane kodem 501.
- **Benchmark na Linuksie.** Zestaw testów działa na Linuksie w CI, ale benchmark nie był tam powtarzany. Uruchomić go na Linuksie z generatorem obciążenia na osobnym hoście, aby uzyskać wiarygodne liczby dla wielu rdzeni.
- **Sprawiedliwość pipeliningu.** Jedno wybudzenie przetwarza wszystkie już zbuforowane żądania (najwyżej około 1 MB). Klient wysyłający wiele maleńkich żądań może na chwilę zająć workera. Potrzebny jest limit żądań na wybudzenie oraz sposób, w jaki `Connection` sygnalizuje, że ma jeszcze zbuforowaną pracę.
- **Timing wheel.** `Connection::on_timeout()` i `phase()` istnieją, ale bezczynne połączenia jeszcze nie wygasają.
- **Tryb edge-triggered**, dopiero po zweryfikowaniu go na Linuksie.
- **Domykanie przy zamykaniu serwera.** `stop()` porzuca obecnie odpowiedzi w trakcie wysyłania.
- **Wyczerpanie deskryptorów.** Przy `EMFILE` acceptor robi krótką pauzę zamiast odrzucać nadmiarowe połączenia.

## Układ repozytorium

```
include/httpd/   nagłówki publiczne      src/       implementacja
tests/           zestaw GoogleTest       fuzz/      cel libFuzzera i korpus
bench/           wrk i benchmarki        docs/      notatki, wykres, surowe liczby
spikes/          sonda epoll-shim
```

## Licencja

[MIT](LICENSE)
