// Napisane z pomocą AI (Claude).
// Weryfikacja: uruchamiane pod ASan/UBSan (standalone_driver albo libFuzzer);
// właściwości niżej to niezmienniki parsera, nie "oczekiwane wartości" z testów.
//
// Format wejścia: bajt 0 = selektor (bit 0: małe limity; reszta: punkt podziału),
// bajty 1.. = surowe dane żądania.
//
// Sprawdzane właściwości:
//  1) brak crashy/UB/odczytów poza buforem (ASan/UBSan),
//  2) niezmienniki wyniku (widoki wewnątrz bufora, kody błędów z dozwolonego zbioru, ...),
//  3) RÓŻNICOWO: wynik parsowania naraz == po 1 bajcie do rosnącego bufora ==
//     w dwóch kawałkach. Rozjazd = błąd w wznawianiu skanowania / stanie parsera.
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <string_view>

#include "httpd/http_parser.hpp"

namespace {

using httpd::HttpParser;
using httpd::ParseResult;
using httpd::ParserLimits;
using httpd::ParseStatus;
using httpd::Request;

[[noreturn]] void violation(const char* what) {
    std::fprintf(stderr, "INVARIANT VIOLATED: %s\n", what);
    std::abort();
}

#define CHECK(cond) \
    do { if (!(cond)) violation(#cond); } while (0)

bool inside(std::string_view v, const std::string& buf) {
    return v.empty() || (v.data() >= buf.data() && v.data() + v.size() <= buf.data() + buf.size());
}

bool is_tchar(unsigned char c) {
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
           std::string_view("!#$%&'*+-.^_`|~").find(static_cast<char>(c)) != std::string_view::npos;
}

std::span<const char> as_span(const std::string& s) { return {s.data(), s.size()}; }

void check_result(const ParseResult& r, const Request& req, const std::string& buf, const ParserLimits& lim) {
    switch (r.status) {
        case ParseStatus::NeedMore:
            CHECK(r.consumed == 0 && r.http_error == 0);
            break;
        case ParseStatus::Error: {
            CHECK(r.consumed == 0);
            const int e = r.http_error;
            CHECK(e == 400 || e == 413 || e == 414 || e == 431 || e == 501 || e == 505);
            break;
        }
        case ParseStatus::Complete: {
            CHECK(r.http_error == 0);
            CHECK(r.consumed > 0 && r.consumed <= buf.size());
            CHECK(req.method == "GET" || req.method == "HEAD" || req.method == "POST" ||
                  req.method == "PUT" || req.method == "DELETE");
            CHECK(req.version_minor == 0 || req.version_minor == 1);
            CHECK(!req.target.empty() && req.target.front() == '/');
            CHECK(req.path.size() + (req.query.empty() ? 0 : req.query.size() + 1) <= req.target.size());
            CHECK(req.path.data() == req.target.data());
            CHECK(inside(req.method, buf) && inside(req.target, buf) && inside(req.path, buf) &&
                  inside(req.query, buf));
            CHECK(req.headers.size() <= lim.max_headers);
            for (const auto& h : req.headers) {
                CHECK(!h.name.empty());
                for (const char c : h.name) CHECK(is_tchar(static_cast<unsigned char>(c)));
                CHECK(inside(h.name, buf) && inside(h.value, buf));
                for (const char c : h.value) CHECK(c != '\r' && c != '\n');
                CHECK(h.value.empty() || (h.value.front() != ' ' && h.value.front() != '\t'));
                CHECK(h.value.empty() || (h.value.back() != ' ' && h.value.back() != '\t'));
            }
            CHECK(req.body.size() <= lim.max_body);
            if (!req.body.empty()) {
                CHECK(req.body.data() >= buf.data());
                CHECK(req.body.data() + req.body.size() <= buf.data() + r.consumed);
            }
            if (req.version_minor == 1) CHECK(req.find_header("host").has_value());
            break;
        }
    }
}

void check_same(const ParseResult& a, const ParseResult& b, const char* what) {
    if (a.status != b.status || a.consumed != b.consumed || a.http_error != b.http_error) {
        std::fprintf(stderr, "MISMATCH (%s): status %d/%d consumed %zu/%zu error %d/%d\n", what,
                     static_cast<int>(a.status), static_cast<int>(b.status), a.consumed, b.consumed,
                     a.http_error, b.http_error);
        std::abort();
    }
}

void check_same_request(const Request& a, const Request& b, const char* what) {
    if (a.method != b.method || a.target != b.target || a.path != b.path || a.query != b.query ||
        a.version_minor != b.version_minor || a.keep_alive != b.keep_alive ||
        a.headers.size() != b.headers.size() ||
        std::string_view(a.body.data(), a.body.size()) != std::string_view(b.body.data(), b.body.size())) {
        std::fprintf(stderr, "REQUEST MISMATCH (%s)\n", what);
        std::abort();
    }
    for (std::size_t i = 0; i < a.headers.size(); ++i) {
        if (a.headers[i].name != b.headers[i].name || a.headers[i].value != b.headers[i].value) {
            std::fprintf(stderr, "HEADER MISMATCH (%s) at %zu\n", what, i);
            std::abort();
        }
    }
}

}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    if (size == 0) return 0;
    const std::uint8_t selector = data[0];
    ++data;
    --size;

    // Małe limity często trafiają w ścieżki 413/414/431 (domyślne są zbyt duże dla krótkich wejść).
    const ParserLimits lim = (selector & 1)
        ? ParserLimits{.max_request_line = 32, .max_headers = 3, .max_header_bytes = 64, .max_body = 10}
        : ParserLimits{};

    // Dokładnie dopasowany bufor na stercie: ASan wykryje odczyt o 1 bajt za daleko.
    const std::string input(reinterpret_cast<const char*>(data), size);

    // A) Całość naraz.
    HttpParser pa(lim);
    Request ra;
    const ParseResult resa = pa.parse(as_span(input), ra);
    check_result(resa, ra, input, lim);

    // B) Po 1 bajcie do rosnącego bufora (realokacje). Kończymy na pierwszym != NeedMore.
    {
        HttpParser pb(lim);
        Request rb;
        std::string acc;
        ParseResult resb;
        for (std::size_t i = 0; i < input.size(); ++i) {
            acc.push_back(input[i]);
            resb = pb.parse(as_span(acc), rb);
            if (resb.status != ParseStatus::NeedMore) break;
        }
        if (input.empty()) resb = ParseResult{};
        check_same(resa, resb, "one-shot vs byte-by-byte");
        if (resb.status == ParseStatus::Complete) {
            check_result(resb, rb, acc, lim);
            check_same_request(ra, rb, "one-shot vs byte-by-byte");
        }
    }

    // C) Dwa kawałki w różnych buforach (symulacja realokacji między wywołaniami).
    if (!input.empty()) {
        const std::size_t k = 1 + (static_cast<std::size_t>(selector >> 1) * 31 + input.size() / 2) % input.size();
        HttpParser pc(lim);
        Request rc;
        const std::string part1 = input.substr(0, k);
        const ParseResult r1 = pc.parse(as_span(part1), rc);
        ParseResult resc = r1;
        const std::string whole = input;  // inny bufor niż part1
        if (r1.status == ParseStatus::NeedMore) resc = pc.parse(as_span(whole), rc);
        check_same(resa, resc, "one-shot vs two chunks");
        if (resc.status == ParseStatus::Complete) {
            check_result(resc, rc, r1.status == ParseStatus::NeedMore ? whole : part1, lim);
            if (r1.status == ParseStatus::NeedMore) check_same_request(ra, rc, "one-shot vs two chunks");
        }
    }
    return 0;
}
