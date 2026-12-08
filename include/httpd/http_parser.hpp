// Napisane z pomocą AI (Claude).
// Weryfikacja: testy jednostkowe (tests/http_parser_test.cpp, w tym podawanie
// po 1 bajcie i z realokacją bufora), build Debug z ASan/UBSan.
#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

namespace httpd {

enum class ParseStatus { NeedMore, Complete, Error };

// Kody HTTP zwracane w ParseResult::http_error.
namespace http_status {
inline constexpr int kBadRequest = 400;
inline constexpr int kPayloadTooLarge = 413;
inline constexpr int kUriTooLong = 414;
inline constexpr int kHeaderFieldsTooLarge = 431;
inline constexpr int kNotImplemented = 501;
inline constexpr int kVersionNotSupported = 505;
}  // namespace http_status

// Twarde limity (ochrona przed DoS). Domyślne wartości z założeń projektu.
struct ParserLimits {
    std::size_t max_request_line = 8 * 1024;   // bez CRLF            -> 414
    std::size_t max_headers = 100;             // liczba nagłówków     -> 431
    std::size_t max_header_bytes = 32 * 1024;  // wszystkie nagłówki   -> 431
    std::size_t max_body = 1024 * 1024;        // Content-Length       -> 413
};

struct HeaderView {
    std::string_view name;
    std::string_view value;  // bez wiodących i końcowych SP/HTAB
};

// Wszystkie widoki (i `body`) wskazują w bufor przekazany do parse(): ważne tylko
// dopóki bufor nie zostanie zmodyfikowany, skompaktowany ani zrealokowany.
// Zawartość jest wiarygodna WYŁĄCZNIE po ParseStatus::Complete.
// `headers` zachowuje pojemność między wywołaniami (brak alokacji w hot path).
struct Request {
    std::string_view method;
    std::string_view target;  // pełny request-target, np. "/a/b?x=1"
    std::string_view path;    // target do '?' (bez dekodowania procentowego)
    std::string_view query;   // po '?', bez samego '?'; puste, gdy brak
    int version_minor = 1;    // HTTP/1.<minor>, tylko 0 lub 1
    bool keep_alive = true;   // wynik z wersji i nagłówka Connection
    std::vector<HeaderView> headers;
    std::span<const char> body;

    // Wyszukiwanie bez rozróżniania wielkości liter; pierwszy pasujący nagłówek.
    std::optional<std::string_view> find_header(std::string_view name) const;
};

struct ParseResult {
    ParseStatus status = ParseStatus::NeedMore;
    std::size_t consumed = 0;  // bajty zajęte przez kompletne żądanie (nagłówki + body)
    int http_error = 0;        // kod HTTP, gdy status == Error
};

// Inkrementalny parser HTTP/1.1, zero-copy. Chunked poza zakresem (-> 501).
//
// Kontrakt użycia (jedno żądanie naraz, jedna instancja na połączenie):
//  * Przy NeedMore wołamy parse() ponownie, gdy bufor urósł. Bufor MUSI zaczynać
//    się od tych samych bajtów (nie kompaktować przed Complete); może być
//    zrealokowany - widoki powstają dopiero przy Complete.
//  * Po Complete/Error stan jest czyszczony. Po Complete odcinamy `consumed`
//    bajtów i wołamy parse() dla następnego (pipelinowanego) żądania.
//  * Skanowanie wznawia od miejsca, w którym skończyło poprzednie wywołanie,
//    więc podawanie po 1 bajcie nie daje kosztu kwadratowego.
class HttpParser {
public:
    explicit HttpParser(ParserLimits limits = {}) : limits_(limits) {}

    ParseResult parse(std::span<const char> input, Request& out);

    // Porzuca stan niedokończonego żądania.
    void reset() noexcept;

private:
    ParseResult parse_impl(std::string_view in, std::span<const char> input, Request& out);
    // 0 = ok, inaczej kod HTTP. `head` kończy się na CRLFCRLF.
    int parse_head(std::string_view head, Request& out, std::uint64_t& content_length) const;

    ParserLimits limits_;

    // Stan wznawiania.
    static constexpr std::size_t kNpos = static_cast<std::size_t>(-1);
    std::size_t line_scan_ = 0;     // skąd szukać końca request line
    std::size_t line_end_ = kNpos;  // offset CRLF kończącego request line
    std::size_t head_scan_ = 0;     // skąd szukać CRLFCRLF
    std::size_t head_end_ = 0;      // offset za CRLFCRLF (ważny, gdy head_ok_)
    std::size_t needed_ = 0;        // head_end_ + Content-Length
    std::uint64_t content_length_ = 0;
    bool head_ok_ = false;          // nagłówki zwalidowane
};

}  // namespace httpd
