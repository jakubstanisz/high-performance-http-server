// Napisane z pomocą AI (Claude).
// Weryfikacja: uruchomione w Release (bez sanitizerów); sens wyników sprawdzony
// krzyżowo (BM_ByteByByte musi rosnąć liniowo - to właśnie dowodzi ochrony O(n)).
//
//   cmake -S . -B build-rel -DCMAKE_BUILD_TYPE=Release -DHTTPD_BUILD_BENCH=ON
//   cmake --build build-rel --target parser_bench && ./build-rel/bench/parser_bench
#include <benchmark/benchmark.h>

#include <string>

#include "httpd/http_parser.hpp"

namespace {

using httpd::HttpParser;
using httpd::ParseStatus;
using httpd::Request;

std::span<const char> as_span(const std::string& s) { return {s.data(), s.size()}; }

const std::string kMinimalGet = "GET / HTTP/1.1\r\nHost: example.com\r\n\r\n";

const std::string kBrowserGet =
    "GET /static/app.js?v=20240101 HTTP/1.1\r\n"
    "Host: www.example.com\r\n"
    "User-Agent: Mozilla/5.0 (Macintosh; Intel Mac OS X 10_15_7) AppleWebKit/605.1.15 (KHTML, like Gecko) Version/17.0 Safari/605.1.15\r\n"
    "Accept: text/html,application/xhtml+xml,application/xml;q=0.9,*/*;q=0.8\r\n"
    "Accept-Language: pl-PL,pl;q=0.9,en;q=0.8\r\n"
    "Accept-Encoding: gzip, deflate, br\r\n"
    "Connection: keep-alive\r\n"
    "Cookie: session=abc123def456; theme=dark; lang=pl\r\n"
    "Referer: https://www.example.com/index.html\r\n"
    "Cache-Control: max-age=0\r\n"
    "Upgrade-Insecure-Requests: 1\r\n"
    "\r\n";

std::string post_with_body(std::size_t body_len) {
    return "POST /upload HTTP/1.1\r\nHost: example.com\r\nContent-Type: application/octet-stream\r\n"
           "Content-Length: " + std::to_string(body_len) + "\r\n\r\n" + std::string(body_len, 'x');
}

std::string request_with_headers(std::size_t n) {
    std::string s = "GET / HTTP/1.1\r\nHost: example.com\r\n";
    for (std::size_t i = 0; i < n; ++i) s += "X-Header-" + std::to_string(i) + ": value-" + std::to_string(i) + "\r\n";
    return s + "\r\n";
}

// Parsowanie całego żądania naraz; parser i Request użyte ponownie (jak na gorącej ścieżce serwera).
// `count_bytes`: dla żądań z dużym body nie raportujemy B/s, bo parser body nie czyta
// (zero-copy: tylko wskazuje na nie), więc przepustowość w bajtach byłaby myląca.
void run_one_shot(benchmark::State& state, const std::string& req, bool count_bytes = true) {
    HttpParser parser;
    Request out;
    for (auto _ : state) {
        auto r = parser.parse(as_span(req), out);
        if (r.status != ParseStatus::Complete) state.SkipWithError("parse did not complete");
        benchmark::DoNotOptimize(r);
        benchmark::DoNotOptimize(out);
    }
    if (count_bytes) {
        state.SetBytesProcessed(static_cast<int64_t>(state.iterations()) * static_cast<int64_t>(req.size()));
    }
    state.SetItemsProcessed(state.iterations());
}

void BM_MinimalGet(benchmark::State& s) { run_one_shot(s, kMinimalGet); }
void BM_BrowserGet(benchmark::State& s) { run_one_shot(s, kBrowserGet); }
void BM_PostBody(benchmark::State& s) { run_one_shot(s, post_with_body(static_cast<std::size_t>(s.range(0))), false); }
void BM_ManyHeaders(benchmark::State& s) { run_one_shot(s, request_with_headers(static_cast<std::size_t>(s.range(0)))); }

// Świeży Request w każdej iteracji: koszt alokacji wektora nagłówków (kontrast z wersją reużywaną).
void BM_BrowserGetFreshRequest(benchmark::State& state) {
    HttpParser parser;
    for (auto _ : state) {
        Request out;
        auto r = parser.parse(as_span(kBrowserGet), out);
        benchmark::DoNotOptimize(r);
        benchmark::DoNotOptimize(out);
    }
    state.SetBytesProcessed(static_cast<int64_t>(state.iterations()) * static_cast<int64_t>(kBrowserGet.size()));
}

// Podawanie po 1 bajcie: czas całego żądania musi rosnąć LINIOWO z rozmiarem (O(n)).
// Gdyby parser skanował od początku przy każdym bajcie, wyszłoby O(n^2).
// Limity poluzowane, żeby zmierzyć zakres szerszy niż domyślne 100 nagłówków.
void BM_ByteByByte(benchmark::State& state) {
    const std::string req = request_with_headers(static_cast<std::size_t>(state.range(0)));
    HttpParser parser(httpd::ParserLimits{.max_request_line = 8 * 1024, .max_headers = 4096,
                                          .max_header_bytes = 512 * 1024, .max_body = 1024 * 1024});
    Request out;
    for (auto _ : state) {
        std::size_t len = 0;
        httpd::ParseResult r;
        for (; len < req.size(); ) {
            ++len;
            r = parser.parse({req.data(), len}, out);
            if (r.status != ParseStatus::NeedMore) break;
        }
        if (r.status != ParseStatus::Complete) state.SkipWithError("parse did not complete");
        benchmark::DoNotOptimize(r);
    }
    state.SetBytesProcessed(static_cast<int64_t>(state.iterations()) * static_cast<int64_t>(req.size()));
    state.SetComplexityN(static_cast<int64_t>(req.size()));
}

BENCHMARK(BM_MinimalGet);
BENCHMARK(BM_BrowserGet);
BENCHMARK(BM_BrowserGetFreshRequest);
BENCHMARK(BM_PostBody)->Arg(0)->Arg(1024)->Arg(64 * 1024);
// Maks. 90: z nagłówkiem Host to 91 < domyślny limit 100 (powyżej parser słusznie zwraca 431).
BENCHMARK(BM_ManyHeaders)->Arg(10)->Arg(50)->Arg(90);
BENCHMARK(BM_ByteByByte)->RangeMultiplier(2)->Range(8, 2048)->Complexity(benchmark::oN);

}  // namespace

int main(int argc, char** argv) {
#ifndef NDEBUG
    benchmark::AddCustomContext("WARNING", "build bez NDEBUG: wyniki nie mają sensu, użyj -DCMAKE_BUILD_TYPE=Release");
#endif
    benchmark::Initialize(&argc, argv);
    if (benchmark::ReportUnrecognizedArguments(argc, argv)) return 1;
    benchmark::RunSpecifiedBenchmarks();
    benchmark::Shutdown();
    return 0;
}
