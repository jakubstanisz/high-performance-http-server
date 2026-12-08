[English](README.md) | [Polski](README.pl.md)

# httpd

An HTTP/1.1 server written in C++20. It uses `epoll` (through `epoll-shim` on macOS) with one event loop per worker thread, an incremental zero-copy request parser, and `writev` for output.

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

The server answers a fixed `Hello, World!` by default. Routing is done by passing a handler, `std::function<void(const Request&, Response&)>`, to `Server`.

The project is an exercise in getting the hard parts of a network server right and checking them, not a production web server. It has no TLS, no HTTP/2 and no chunked transfer encoding (see [Future work](#future-work)).

## Architectural highlights

**Poller and Waker.** `Poller` is a thin wrapper over `epoll`, level-triggered, with a backend-neutral event mask. On macOS it runs on `epoll-shim`, which implements the `epoll` API on top of `kqueue`. A probe program (`spikes/epoll_spike.cpp`, results in [`docs/poller_spike.md`](docs/poller_spike.md)) showed that `epoll-shim` reports edge-triggered readiness again after a partial read, which Linux does not. For that reason the server is level-triggered; edge-triggered mode is left as a later optimization to verify on Linux. `Waker` wakes a thread blocked in `Poller::wait` and is built on a non-blocking pipe, so there is one code path on every platform (`epoll-shim` does provide `eventfd`, but a pipe was chosen for uniformity).

**Threading model.** The thread that calls `Server::run()` is the acceptor and has its own `Poller`. It hands accepted file descriptors round-robin to N `Worker`s. Each `Worker` is a `std::jthread` with its own `Poller`, its own `Waker` and a map of the connections it owns, so connection state is touched by one thread only and needs no locks. The hand-off is a mutex-protected queue plus `Waker::wake()`; ownership of the fd passes to the worker on `submit()`, and a worker that has already stopped closes the fd instead of leaking it. Shutdown uses `std::stop_token` and the `Waker`. `Server::request_stop()` consists of an atomic store and a `write(2)`, so it can be called from a signal handler.

**Zero-copy parser with O(n) behavior.** `HttpParser` takes a `std::span<const char>` and exposes the method, target, headers and body as `std::string_view`s into the connection buffer. It is incremental: it remembers how far it has scanned for the end of the request line and of the headers, and it validates the headers once. Feeding a request one byte at a time therefore costs O(n), not O(n^2); the benchmark below measures this. The views are produced only when a request is complete, so the caller may reallocate its buffer between calls. Limits are enforced as soon as they are crossed, not after buffering the data: request line 8 KB (414), 100 headers or 32 KB of headers (431), 1 MB body (413). Ambiguous requests are rejected: `Content-Length` together with `Transfer-Encoding`, duplicate `Content-Length` or `Host`, whitespace before the colon, obsolete line folding, bare LF and control characters.

**Output with `writev`.** `Connection` sends the response header block and the body with one `writev` call over two separate buffers, without copying them into a single buffer. The body can be a view of static data or even of the request buffer.

**Backpressure.** When the socket does not accept the whole response, `Connection` records the offset, switches its poller interest from readable to writable, and does not read from that socket until the response has been sent. Requests that were already buffered when a response completes (pipelining) are processed from the write path, because the socket is empty and the level-triggered poller will not report anything.

**Buffer lifetime.** The read buffer is compacted only at an idle point: the previous response is fully sent and the parser is in its initial state. Until then, views into the request stay valid, which is what allows a handler to return a view of the request body as its response without a copy. A large idle buffer is released after the request.

## Architecture

```mermaid
flowchart LR
    clients(["Clients"]) -->|TCP connect| acceptor

    subgraph srv ["Server"]
        acceptor["Acceptor<br/>Poller + listening socket"]

        subgraph w0 ["Worker 0 - std::jthread"]
            poll0["Poller<br/>epoll or epoll-shim"] --> conn0["Connection<br/>read buffer, writev, keep-alive"]
            conn0 --> parser0["HttpParser<br/>zero-copy, limits"]
            parser0 --> handler0["Handler<br/>Request to Response"]
        end

        subgraph wn ["Worker N-1 - std::jthread"]
            pollN["Poller"] --> connN["Connection"]
            connN --> parserN["HttpParser"]
            parserN --> handlerN["Handler"]
        end

        acceptor -->|"fd, round-robin<br/>queue + Waker wake"| poll0
        acceptor -->|"fd, round-robin<br/>queue + Waker wake"| pollN
    end
```

| Component | Responsibility |
|---|---|
| `Server` | Listening socket, acceptor loop, round-robin hand-off, shutdown. |
| `Worker` | One event loop per thread; adopts new fds, dispatches events to connections, updates poller interest. |
| `Connection` | One socket: read buffer, `writev` output, backpressure, keep-alive, `on_timeout()` hook. |
| `HttpParser` | Incremental, zero-copy request parser with limits. |
| `Poller`, `Waker` | `epoll` wrapper and pipe-based wake-up. |
| `ThreadPool` | General task pool (`std::jthread`) for work outside the I/O loop; not used by the server loop itself. |

## Performance

End-to-end throughput measured with `wrk`, varying the number of server workers:

| Server workers | Requests/sec (mean of 3 runs) | min - max | Latency p99 (mean) |
|---:|---:|---:|---:|
| 1 | 241,847 | 239,611 - 245,655 | 0.46 ms |
| 2 | 193,483 | 192,785 - 194,016 | 0.63 ms |
| 4 | 182,775 | 182,068 - 183,821 | 0.42 ms |

![Throughput vs. server workers](docs/performance.png)

Setup: Apple M5 (4 performance and 6 efficiency cores), macOS, Release build, Apple clang 21. `wrk` 4.2.0 with 4 threads and 64 keep-alive connections, 10 s per run after a 3 s warm-up, fixed 13-byte response, loopback, `wrk` and server on the same machine. No socket errors or non-2xx responses in any run. Per-run numbers are in [`docs/performance.csv`](docs/performance.csv); `bench/run_wrk.sh` reproduces the measurement.

### Limitation: these numbers do not show multi-core scaling

Throughput decreased when workers were added, so this benchmark does not demonstrate scaling. The cause was investigated before the numbers were published:

- One worker is not saturated. It uses about 0.85 of a core for roughly 240k requests/s, about 3.5 microseconds of CPU per request.
- With 4 workers, `httpd` uses about 330% CPU instead of 87%, and `wrk` 344% instead of 212%, to serve fewer requests. That is roughly 5 times more CPU per request for `httpd` (about 3.6 to 18 microseconds).
- A wall-clock sampling profile of the 4-worker server (idle waits included) puts nearly all samples in `read`, `writev`, `kevent` and `poll`, and almost none in user space. There is no visible lock contention or hot spot in this code or in `epoll-shim`.
- `kernel_task` is at about one core (94-101%) with both 1 and 4 workers. A single `wrk` thread against a single worker already reaches about 250k requests/s, and raising the connection count to 1024 does not change the picture.

The most likely explanation is that the macOS loopback path, which client and server share on one machine, is the limiting factor, and additional server threads add kernel lock contention. This is an inference from indirect evidence, not a proven cause. What the numbers do support: a single worker sustains about 240k requests/s at p99 below 0.5 ms and is not the bottleneck on this setup. Scaling numbers need a Linux machine with the load generator on a separate host, which has not been done.

### Parser micro-benchmark

Google Benchmark, Release build, one core:

| Case | Result |
|---|---|
| Minimal `GET` | 31 ns |
| Browser-like `GET`, 10 headers | 340 ns (about 2.9 million requests/s) |
| Cost per header | about 25 ns |
| One byte at a time, 8 to 2048 headers | 181-189 MiB/s, constant (linear total time) |

## Build and run

### macOS

```bash
brew install cmake epoll-shim googletest      # wrk is optional: brew install wrk
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug  # Debug enables ASan and UBSan
cmake --build build
ctest --test-dir build                        # 99 tests
./build/httpd --port 8080 --workers 4
```

CMake finds `epoll-shim` through the config package that Homebrew installs; `pkg-config` is not needed.

### Linux (verified in CI)

```bash
sudo apt install build-essential cmake libgtest-dev   # Debian/Ubuntu package names
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build && ctest --test-dir build
./build/httpd --port 8080 --workers 4
```

The workflow in [`.github/workflows/ci.yml`](.github/workflows/ci.yml) builds and tests on Ubuntu with GCC on every push and pull request to `main`: a Release build with the full test suite, and Debug builds with ASan + UBSan and with TSan. The code uses the portable `epoll` API and ignores `SIGPIPE` under `#ifdef __linux__`.

### Other targets and options

```bash
cmake -S . -B build-tsan -DCMAKE_BUILD_TYPE=Debug -DHTTPD_SANITIZE_THREAD=ON   # TSan instead of ASan/UBSan
cmake -S . -B build-rel -DCMAKE_BUILD_TYPE=Release -DHTTPD_BUILD_BENCH=ON      # parser benchmark (needs Google Benchmark)
cmake -S . -B build-fuzz -DHTTPD_BUILD_FUZZ=ON                                 # fuzz target, see fuzz/README.md
bench/run_wrk.sh && python3 bench/plot_results.py                              # end-to-end benchmark and chart
./build/httpd --help                                                           # --port N --workers N --bind ADDR
```

## Docker

The server can run in a container without installing a compiler or any dependencies:

```bash
docker compose up --build -d
```

The server is then available at <http://localhost:8080>.

```bash
curl -i http://localhost:8080/
docker compose logs
docker compose down      # stops the server (graceful shutdown on SIGTERM)
```

Older installations that still ship the standalone `docker-compose` binary use the same arguments: `docker-compose up --build -d`.

Without Compose, and with different arguments:

```bash
docker build -t httpd .
docker run --rm -p 8080:8080 httpd
docker run --rm -p 9000:9000 httpd --port 9000 --workers 8
```

The [`Dockerfile`](Dockerfile) is multi-stage. The builder stage compiles a Release build without tests on Ubuntu 24.04; the final image is also Ubuntu 24.04 and contains only the `httpd` binary, which runs as an unprivileged user and as PID 1 in exec form, so `docker stop` shuts it down cleanly. The runtime image is Ubuntu rather than `debian:bookworm-slim` on purpose: a binary built against glibc 2.39 references glibc 2.38 symbols and does not start on Bookworm's glibc 2.36. The image is built for the architecture of the host. CI builds the image and smoke-tests it on every push.

## Verification

- **Tests.** 99 GoogleTest tests: unit tests per component and end-to-end tests over real loopback TCP (keep-alive, `Connection: close`, pipelining, requests split across segments, a 4 MiB response to a slow reader, abrupt disconnects, a file descriptor leak check, shutdown).
- **Sanitizers.** The suite is run under ASan and UBSan (Debug default) and under TSan, and in a Release build, on macOS locally and on Linux in CI. Concurrency-sensitive tests were also repeated many times on macOS to look for flakiness.
- **Fuzzing.** The parser has a libFuzzer target (and a simple standalone mutation driver for compilers without libFuzzer, such as Apple clang). Besides crashes, it checks a differential property: the result must be identical when a request arrives in one piece, one byte at a time into a reallocating buffer, or in two chunks. Runs so far: 1.76 million libFuzzer executions (45 s) and 1 million standalone mutations, with no violations.
- **Mutation testing, done by hand.** No mutation-testing framework was used. Defects were injected deliberately (compacting the buffer before the response is sent, removing backpressure, a wrong `writev` offset, a leaked descriptor, not waking workers on stop, and others) to confirm that the tests fail. This found one test that was too weak, the shutdown latency check, which was tightened.

What this does not cover: Linux is covered by the CI workflow only (Ubuntu, GCC, x86-64), with no Linux benchmark; the fuzzing runs are short and were done on macOS; there is no long-duration stability test; and the benchmarks come from a single machine.

## AI-assisted workflow

The project was built with an AI agent (Claude, run from CLion) as a pair programmer. The architecture and the scope were decided by the author: the threading model, `epoll-shim` behind a `Poller` interface, level-triggered mode, a pipe-based `Waker`, which parts to leave out. The agent proposed a plan, implemented it in small steps, and reported problems; the author accepted or changed each step before the next one. Source files written by the agent say so in a header comment together with how they were verified. Correctness is checked by the tools listed above (tests, sanitizers, fuzzing, injected defects), and their results were reviewed by the author; the agent's own statements were not treated as evidence.

## Future work

- **Chunked transfer encoding.** `Transfer-Encoding` is currently answered with 501.
- **Benchmark on Linux.** The test suite runs on Linux in CI, but the benchmark has not been repeated there. Run it on Linux with the load generator on a separate host to get real multi-core numbers.
- **Pipelining fairness.** One wake-up processes every request already buffered (at most about 1 MB). A client sending many tiny requests can occupy a worker for a moment. This needs a per-wake-up request limit and a way for `Connection` to signal that it still has buffered work.
- **Timing wheel.** `Connection::on_timeout()` and `phase()` exist, but idle connections do not expire yet.
- **Edge-triggered mode**, only after it has been verified on Linux.
- **Draining on shutdown.** `stop()` currently drops responses that are in flight.
- **File descriptor exhaustion.** On `EMFILE` the acceptor pauses briefly instead of shedding load.

## Layout

```
include/httpd/   public headers          src/       implementation
tests/           GoogleTest suite        fuzz/      libFuzzer target and corpus
bench/           wrk and parser benches  docs/      notes, chart, raw numbers
spikes/          epoll-shim probe
```

## License

[MIT](LICENSE)
