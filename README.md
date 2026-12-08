<div align="center">

# ⚡ httpd

**A from-scratch HTTP/1.1 server in C++20: event-driven, zero-copy, and verified with sanitizers, fuzzing and mutation checks.**

![C++20](https://img.shields.io/badge/C++-20-blue)
![CMake](https://img.shields.io/badge/CMake-3.25+-green)
![Platform](https://img.shields.io/badge/Platform-macOS%20%28tested%29%20%7C%20Linux%20%28untested%29-lightgrey)
![License](https://img.shields.io/badge/License-MIT-yellow)

</div>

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

## ✨ Features

- 🧵 **Acceptor + N workers**, each worker owns its own `Poller`, `Waker` and connections, so connection state needs no locks.
- 📄 **Zero-copy HTTP/1.1 parser**: `std::span<const char>` in, `std::string_view` out; headers and body are views into the connection buffer.
- 📈 **O(n) incremental parsing**: the parser remembers where it stopped, so a client sending one byte at a time cannot force quadratic work (measured, see below).
- 🛡️ **Hard limits and smuggling defenses**: request line 8 KB (414), 100 headers / 32 KB (431), 1 MB body (413); `Content-Length` + `Transfer-Encoding`, duplicate `Content-Length`/`Host`, obs-fold and bare LF are rejected.
- 📤 **`writev` scatter-gather output**: headers and body are sent from separate buffers without being copied into one.
- 🚦 **Backpressure**: while a response is only partially written, nothing more is read from that socket; `EPOLLOUT` interest is switched on and off by the connection state.
- 🔁 **Keep-alive and pipelining**, including requests that were already buffered when the previous response finished.
- 🧯 **Graceful shutdown**: `std::jthread` + `std::stop_token` + `Waker`; `request_stop()` is async-signal-safe, so `SIGINT`/`SIGTERM` stop the server cleanly.
- 🔌 **Portable I/O layer**: a thin level-triggered `Poller` over native `epoll` (Linux) or `epoll-shim` (macOS).
- 🧪 **Verified, not just tested**: ASan, UBSan and TSan builds, differential fuzzing (libFuzzer) and mutation checks (details below).

## 🏗️ Architecture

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
| `Server` | Listening socket, acceptor loop, round-robin hand-off, shutdown (`request_stop()` / `stop()`). |
| `Worker` | One event loop per thread: adopts new fds from its queue, dispatches `on_readable` / `on_writable`, updates the poller when the connection's interest changes. |
| `Connection` | One socket: growing read buffer (compacted only when idle), `writev` output, backpressure, keep-alive, `on_timeout()` hook. |
| `HttpParser` | Incremental, zero-copy request parser with limits. |
| `Poller` / `Waker` | `epoll` wrapper and a pipe-based wake-up (no `eventfd`, so one code path everywhere). |
| `ThreadPool` | Generic task pool (`std::jthread`, graceful drain) for work outside the I/O loop. |

Routing is a lambda: `Server::Handler = std::function<void(const Request&, Response&)>`.

## 🚀 Performance

![Throughput vs. worker threads](docs/performance.png)

| Server workers | Requests/sec (mean of 3 runs) | min - max | Latency p99 (mean) |
|---:|---:|---:|---:|
| 1 | **241,847** | 239,611 - 245,655 | 0.46 ms |
| 2 | 193,483 | 192,785 - 194,016 | 0.63 ms |
| 4 | 182,775 | 182,068 - 183,821 | 0.42 ms |

*Apple M5 (4 performance + 6 efficiency cores), macOS, Release build, Apple clang 21. `wrk` 4.2.0 with 4 threads and 64 keep-alive connections, 10 s per run after a 3 s warm-up, `Hello, World!` responses over loopback. Raw per-run numbers: [`docs/performance.csv`](docs/performance.csv). Reproduce with `bench/run_wrk.sh`.*

### ⚠️ Read this before drawing conclusions

**These numbers do not show multi-core scaling, and we are not claiming any.** Throughput *fell* when workers were added. Rather than hide that, we investigated:

- One worker is **not saturated**: it uses about 0.85 of a core to serve ~240k req/s (~3.5 µs of CPU per request).
- With 4 workers the processes burn far more CPU (`httpd` 87% -> 330%, `wrk` 212% -> 344%) for *fewer* requests: roughly 5x more CPU per request for `httpd` (~3.6 µs -> ~18 µs).
- A wall-clock sampling profile of the 4-worker server (idle waits included) shows the samples in `read`/`writev`/`kevent`/`poll` and almost none in user space: no sign of lock contention or a hot spot in our code or in epoll-shim.
- `kernel_task` sits at ~1 core (94-101%) in **both** configurations; a *single* `wrk` thread against a single worker already reaches the same ~250k ceiling; raising connections to 1024 does not change the picture.

The most likely explanation is that **the macOS loopback path, shared by client and server on one machine, is the limiting factor**, and extra server threads only add kernel lock contention. This is an inference from indirect evidence, not a proof. The meaningful numbers here are therefore "one worker sustains ~240k req/s at p99 < 0.5 ms and is not the bottleneck". Real scaling numbers need Linux with the load generator on a separate host (see [Future Work](#-future-work)).

### Parser micro-benchmark (Google Benchmark, one core)

| Case | Result |
|---|---|
| Minimal `GET` | 31 ns |
| Browser-like `GET` (10 headers) | 340 ns (**~2.9M requests/s**) |
| Cost per header | ~25 ns |
| 1 byte at a time, 8 -> 2048 headers | constant 181-189 MiB/s, i.e. **linear, O(n)** |

## 🛠️ Build & Run

### macOS (Apple Silicon / Intel)

```bash
brew install cmake epoll-shim googletest       # wrk is optional: brew install wrk
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug   # ASan + UBSan in Debug
cmake --build build
ctest --test-dir build                         # 99 tests
./build/httpd --port 8080 --workers 4
```

`epoll-shim` provides the `epoll` API on top of `kqueue`; CMake finds it through its Homebrew config package (no `pkg-config` needed).

### Linux (not yet verified)

```bash
sudo apt install build-essential cmake libgtest-dev   # package names for Debian/Ubuntu
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build && ctest --test-dir build
./build/httpd --port 8080 --workers 4
```

> The code is written against the portable `epoll` API and ignores `SIGPIPE` under `#ifdef __linux__`, but it has **only been built and tested on macOS** so far. Treat Linux as untested until you have run the suite there.

### More

```bash
cmake -S . -B build-tsan -DCMAKE_BUILD_TYPE=Debug -DHTTPD_SANITIZE_THREAD=ON   # TSan instead of ASan/UBSan
cmake -S . -B build-rel -DCMAKE_BUILD_TYPE=Release -DHTTPD_BUILD_BENCH=ON      # parser benchmark
cmake -S . -B build-fuzz -DHTTPD_BUILD_FUZZ=ON                                 # fuzzing, see fuzz/README.md
bench/run_wrk.sh && python3 bench/plot_results.py                              # end-to-end benchmark + chart
./build/httpd --help                                                           # --port N --workers N --bind ADDR
```

## 🔬 How it was verified

- **99 tests**: unit tests per component plus end-to-end tests over real loopback TCP (keep-alive, `Connection: close`, pipelining, fragmented requests, 4 MiB to a slow reader, abrupt disconnects, fd-leak check, graceful stop). Run under ASan/UBSan, TSan and Release, with repeated runs to catch flakiness.
- **Differential fuzzing** of the parser: the result must be identical whether a request arrives in one piece, one byte at a time into a *reallocating* buffer, or in two chunks. 1.76M libFuzzer executions and 1M standalone mutations found no violations.
- **Mutation checks**: critical tests were validated by deliberately breaking the code (compacting the buffer before the response is sent, removing backpressure, a wrong `writev` offset, leaking fds, not waking workers on stop, ...) and confirming that tests fail. At least one test (the shutdown-latency check) turned out to be too weak this way and was tightened.
- **Findings are written down, not hidden**: [`docs/poller_spike.md`](docs/poller_spike.md) records that epoll-shim's edge-triggered mode differs from Linux (so the server is level-triggered), and the performance section above records the non-scaling result.

## 🤖 AI-Assisted Workflow

This project was built in an AI-assisted engineering style: an AI agent (Claude, driven from CLion) acted as a pair programmer that planned first, then implemented one small step at a time, with a human approving the architecture and each stage. Every AI-written file carries a header stating that and how it was verified, and no AI-generated production code was committed without tests and sanitizer runs. The agent was expected to report problems instead of papering over them (the epoll-shim edge-triggered difference and the benchmark that did not scale are both examples), and correctness claims are backed by tests, fuzzing and mutation checks rather than by the agent's say-so.

## 🧭 Future Work

Known, deliberate limitations:

- **Chunked transfer encoding**: `Transfer-Encoding` is answered with `501`.
- **Timing wheel**: `Connection::on_timeout()` and `phase()` are ready, but idle connections do not expire yet.
- **Pipelining fairness**: one wake-up serves every request already buffered (bounded to ~1 MB), so a client sending many tiny requests can occupy a worker briefly. Needs a per-wake-up request cap and a "more work pending" signal.
- **Scaling measurements**: repeat the benchmark on Linux with the load generator on a separate host to obtain real multi-core numbers.
- **Linux verification**: run the full suite (and the sanitizers) on native `epoll`.
- **Edge-triggered mode**: only as an optimization, after verifying it on Linux (see the spike notes).
- **Graceful drain**: `stop()` drops in-flight responses instead of finishing them.
- **`EMFILE` handling**: the acceptor backs off briefly instead of shedding load.
- **Not implemented**: TLS, HTTP/2, percent-decoding of paths, `Expect: 100-continue`.

## 📁 Layout

```
include/httpd/  public headers        src/     implementation        tests/   GoogleTest suite
bench/          wrk + parser benches  fuzz/    libFuzzer target      docs/    notes, chart, raw numbers
spikes/         one-off epoll-shim probe
```

## 📄 License

[MIT](LICENSE)
