// Napisane z pomocą AI (Claude).
// Weryfikacja: uruchomione na korpusie ziaren pod ASan/UBSan (ctest: fuzz_smoke).
//
// Minimalny sterownik dla LLVMFuzzerTestOneInput, gdy kompilator nie ma libFuzzera
// (np. Apple Clang). To NIE jest fuzzer sterowany pokryciem: tylko odtworzenie
// korpusu plus losowe mutacje ziaren. Do poważnego fuzzingu użyj libFuzzera
// (-DHTTPD_USE_LIBFUZZER=ON), patrz fuzz/README.md.
//
// Użycie: http_parser_fuzz [-runs=N] [-seed=S] <plik_lub_katalog>...
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <random>
#include <string>
#include <vector>

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size);

namespace {

using Bytes = std::vector<std::uint8_t>;
namespace fs = std::filesystem;

Bytes read_file(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    return Bytes(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
}

const char* const kTokens[] = {
    "\r\n", "\r\n\r\n", "\n", "\r", ": ", ":", " ", "\t", "HTTP/1.1", "HTTP/1.0", "GET ", "POST ", "HEAD ",
    "Host: h", "Content-Length: ", "Transfer-Encoding: chunked", "Connection: close", "0", "99999999999999999999",
    "/", "?", "\x01", "\x7f", "\xff",
};

void mutate(Bytes& b, std::mt19937_64& rng) {
    const int n = 1 + static_cast<int>(rng() % 4);
    for (int i = 0; i < n; ++i) {
        switch (rng() % 6) {
            case 0:  // zmiana bajtu
                if (!b.empty()) b[rng() % b.size()] = static_cast<std::uint8_t>(rng());
                break;
            case 1:  // wstawienie losowego bajtu
                b.insert(b.begin() + static_cast<std::ptrdiff_t>(rng() % (b.size() + 1)), static_cast<std::uint8_t>(rng()));
                break;
            case 2:  // usunięcie zakresu
                if (!b.empty()) {
                    const std::size_t pos = rng() % b.size();
                    const std::size_t len = 1 + rng() % std::min<std::size_t>(8, b.size() - pos);
                    b.erase(b.begin() + static_cast<std::ptrdiff_t>(pos), b.begin() + static_cast<std::ptrdiff_t>(pos + len));
                }
                break;
            case 3: {  // powielenie zakresu
                if (b.empty()) break;
                const std::size_t pos = rng() % b.size();
                const std::size_t len = 1 + rng() % std::min<std::size_t>(16, b.size() - pos);
                const Bytes chunk(b.begin() + static_cast<std::ptrdiff_t>(pos), b.begin() + static_cast<std::ptrdiff_t>(pos + len));
                b.insert(b.begin() + static_cast<std::ptrdiff_t>(rng() % (b.size() + 1)), chunk.begin(), chunk.end());
                break;
            }
            default: {  // wstawienie tokenu istotnego dla HTTP
                const char* t = kTokens[rng() % (sizeof kTokens / sizeof *kTokens)];
                b.insert(b.begin() + static_cast<std::ptrdiff_t>(rng() % (b.size() + 1)), t, t + std::strlen(t));
                break;
            }
        }
    }
    if (b.size() > 4096) b.resize(4096);
}

}  // namespace

int main(int argc, char** argv) {
    std::uint64_t runs = 0;
    std::uint64_t seed = 1;
    std::vector<Bytes> pool;

    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a.rfind("-runs=", 0) == 0) { runs = std::strtoull(a.c_str() + 6, nullptr, 10); continue; }
        if (a.rfind("-seed=", 0) == 0) { seed = std::strtoull(a.c_str() + 6, nullptr, 10); continue; }
        std::error_code ec;
        if (fs::is_directory(a, ec)) {
            std::vector<fs::path> files;
            for (const auto& e : fs::directory_iterator(a)) if (e.is_regular_file()) files.push_back(e.path());
            std::sort(files.begin(), files.end());  // deterministycznie
            for (const auto& f : files) pool.push_back(read_file(f));
        } else if (fs::is_regular_file(a, ec)) {
            pool.push_back(read_file(a));
        } else {
            std::fprintf(stderr, "skip: %s\n", a.c_str());
        }
    }

    for (const auto& s : pool) LLVMFuzzerTestOneInput(s.data(), s.size());
    std::printf("replayed %zu seed(s)\n", pool.size());

    if (pool.empty()) pool.push_back(Bytes{0});
    std::mt19937_64 rng(seed);
    for (std::uint64_t i = 0; i < runs; ++i) {
        Bytes b = pool[rng() % pool.size()];
        mutate(b, rng);
        LLVMFuzzerTestOneInput(b.data(), b.size());
        if (pool.size() < 2000 && rng() % 16 == 0) pool.push_back(std::move(b));  // ewolucja puli
    }
    std::printf("ran %llu mutated input(s), seed=%llu: no violations\n",
                static_cast<unsigned long long>(runs), static_cast<unsigned long long>(seed));
    return 0;
}
