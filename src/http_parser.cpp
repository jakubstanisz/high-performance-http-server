// Napisane z pomocą AI (Claude).
// Weryfikacja: testy jednostkowe (tests/http_parser_test.cpp, w tym podawanie
// po 1 bajcie i z realokacją bufora), build Debug z ASan/UBSan.
#include "nowyprojekcik/http_parser.hpp"

#include <algorithm>

namespace nowy {

namespace {

using namespace std::string_view_literals;
namespace st = http_status;

// RFC 9110 token: znaki dozwolone w nazwie metody i nazwie nagłówka.
constexpr bool is_tchar(unsigned char c) {
    if (c >= '0' && c <= '9') return true;
    if (c >= 'a' && c <= 'z') return true;
    if (c >= 'A' && c <= 'Z') return true;
    return std::string_view("!#$%&'*+-.^_`|~").find(static_cast<char>(c)) != std::string_view::npos;
}

constexpr bool is_ows(char c) { return c == ' ' || c == '\t'; }

constexpr char to_lower(char c) { return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c; }

// `lower` musi być już zapisane małymi literami.
bool iequals(std::string_view a, std::string_view lower) {
    if (a.size() != lower.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (to_lower(a[i]) != lower[i]) return false;
    }
    return true;
}

std::string_view trim_ows(std::string_view v) {
    while (!v.empty() && is_ows(v.front())) v.remove_prefix(1);
    while (!v.empty() && is_ows(v.back())) v.remove_suffix(1);
    return v;
}

// field-value: bez znaków sterujących (poza HTAB) i bez DEL. Odrzuca też gołe CR/LF.
bool is_valid_field_value(std::string_view v) {
    return std::none_of(v.begin(), v.end(), [](char ch) {
        const auto c = static_cast<unsigned char>(ch);
        return (c < 0x20 && c != '\t') || c == 0x7f;
    });
}

bool is_valid_target(std::string_view t) {
    return std::none_of(t.begin(), t.end(), [](char ch) {
        const auto c = static_cast<unsigned char>(ch);
        return c <= 0x20 || c == 0x7f;
    });
}

// Czy lista rozdzielona przecinkami (np. wartość Connection) zawiera token.
bool list_has_token(std::string_view list, std::string_view lower_token) {
    while (!list.empty()) {
        const auto comma = list.find(',');
        const auto item = trim_ows(list.substr(0, comma));
        if (iequals(item, lower_token)) return true;
        if (comma == std::string_view::npos) break;
        list.remove_prefix(comma + 1);
    }
    return false;
}

// 0 = ok; 400 = zła składnia; 413 = za duża wartość (ponad limit lub nie mieści się w liczbie).
int parse_content_length(std::string_view v, std::uint64_t max_body, std::uint64_t& out) {
    if (v.empty()) return st::kBadRequest;
    if (!std::all_of(v.begin(), v.end(), [](char c) { return c >= '0' && c <= '9'; })) {
        return st::kBadRequest;  // także "+5", "-1", "1e3", "0x10"
    }
    while (v.size() > 1 && v.front() == '0') v.remove_prefix(1);
    if (v.size() > 18) return st::kPayloadTooLarge;  // 10^18 < 2^63: bez ryzyka przepełnienia
    std::uint64_t n = 0;
    for (const char c : v) n = n * 10 + static_cast<std::uint64_t>(c - '0');
    if (n > max_body) return st::kPayloadTooLarge;
    out = n;
    return 0;
}

}  // namespace

std::optional<std::string_view> Request::find_header(std::string_view name) const {
    const auto it = std::find_if(headers.begin(), headers.end(), [&](const HeaderView& h) {
        if (h.name.size() != name.size()) return false;
        for (std::size_t i = 0; i < name.size(); ++i) {
            if (to_lower(h.name[i]) != to_lower(name[i])) return false;
        }
        return true;
    });
    if (it == headers.end()) return std::nullopt;
    return it->value;
}

void HttpParser::reset() noexcept {
    line_scan_ = 0;
    line_end_ = kNpos;
    head_scan_ = 0;
    head_end_ = 0;
    needed_ = 0;
    content_length_ = 0;
    head_ok_ = false;
}

ParseResult HttpParser::parse(std::span<const char> input, Request& out) {
    ParseResult r = parse_impl(std::string_view(input.data(), input.size()), input, out);
    if (r.status != ParseStatus::NeedMore) reset();
    return r;
}

ParseResult HttpParser::parse_impl(std::string_view in, std::span<const char> input, Request& out) {
    const auto fail = [](int code) { return ParseResult{ParseStatus::Error, 0, code}; };

    if (!head_ok_) {
        // 1) Koniec request line (wznawiamy skanowanie tam, gdzie skończyliśmy).
        if (line_end_ == kNpos) {
            const auto pos = in.find("\r\n"sv, line_scan_);
            if (pos == std::string_view::npos) {
                // Ostatni bajt może być początkiem CRLF, więc cofamy się o 1.
                line_scan_ = in.empty() ? 0 : in.size() - 1;
                if (in.size() > limits_.max_request_line + 1) return fail(st::kUriTooLong);
                return {};
            }
            line_end_ = pos;
        }
        if (line_end_ > limits_.max_request_line) return fail(st::kUriTooLong);

        // 2) Koniec nagłówków (CRLFCRLF).
        const std::size_t headers_begin = line_end_ + 2;
        const auto term = in.find("\r\n\r\n"sv, head_scan_);
        if (term == std::string_view::npos) {
            head_scan_ = in.size() >= 3 ? in.size() - 3 : 0;
            // Konserwatywnie: błąd tylko wtedy, gdy blok na pewno się nie zmieści.
            if (in.size() > headers_begin && in.size() - headers_begin > limits_.max_header_bytes + 4) {
                return fail(st::kHeaderFieldsTooLarge);
            }
            return {};
        }
        const std::size_t header_bytes = term + 2 - headers_begin;  // wiersze nagłówków z ich CRLF
        if (header_bytes > limits_.max_header_bytes) return fail(st::kHeaderFieldsTooLarge);

        head_end_ = term + 4;
        std::uint64_t cl = 0;
        if (const int err = parse_head(in.substr(0, head_end_), out, cl)) return fail(err);
        content_length_ = cl;
        needed_ = head_end_ + static_cast<std::size_t>(cl);
        head_ok_ = true;

        if (in.size() < needed_) {
            // Nagłówki dobre, brakuje body. Czyścimy widoki: bufor może zostać
            // zrealokowany przed następnym wywołaniem (wypełnimy je ponownie).
            out.headers.clear();
            out.method = out.target = out.path = out.query = {};
            return {};
        }
    } else if (in.size() < needed_) {
        return {};  // O(1): czekamy na resztę body
    } else {
        // Body kompletne; widoków z poprzedniego wywołania nie ufamy, parsujemy nagłówki ponownie.
        std::uint64_t cl = 0;
        if (const int err = parse_head(in.substr(0, head_end_), out, cl)) return fail(err);
    }

    out.body = input.subspan(head_end_, static_cast<std::size_t>(content_length_));
    return {ParseStatus::Complete, needed_, 0};
}

int HttpParser::parse_head(std::string_view head, Request& out, std::uint64_t& content_length) const {
    out.headers.clear();
    out.body = {};

    // --- request line -------------------------------------------------------
    const std::size_t line_end = head.find("\r\n"sv);
    const std::string_view line = head.substr(0, line_end);

    const auto sp1 = line.find(' ');
    const auto sp2 = sp1 == std::string_view::npos ? sp1 : line.find(' ', sp1 + 1);
    if (sp2 == std::string_view::npos || line.find(' ', sp2 + 1) != std::string_view::npos) {
        return st::kBadRequest;  // musi być dokładnie: METHOD SP target SP version
    }
    const std::string_view method = line.substr(0, sp1);
    const std::string_view target = line.substr(sp1 + 1, sp2 - sp1 - 1);
    const std::string_view version = line.substr(sp2 + 1);

    if (method.empty() || !std::all_of(method.begin(), method.end(),
                                       [](char c) { return is_tchar(static_cast<unsigned char>(c)); })) {
        return st::kBadRequest;
    }
    if (target.empty() || target.front() != '/' || !is_valid_target(target)) return st::kBadRequest;

    // Wersja: dokładnie "HTTP/<cyfra>.<cyfra>".
    if (version.size() != 8 || version.substr(0, 5) != "HTTP/"sv || version[6] != '.' ||
        version[5] < '0' || version[5] > '9' || version[7] < '0' || version[7] > '9') {
        return st::kBadRequest;
    }
    if (version != "HTTP/1.1"sv && version != "HTTP/1.0"sv) return st::kVersionNotSupported;
    const int minor = version[7] - '0';

    // Metoda poprawna składniowo, ale spoza obsługiwanego zbioru => 501 (RFC 9110).
    if (method != "GET"sv && method != "HEAD"sv && method != "POST"sv && method != "PUT"sv &&
        method != "DELETE"sv) {
        return st::kNotImplemented;
    }

    out.method = method;
    out.target = target;
    const auto q = target.find('?');
    out.path = target.substr(0, q);
    out.query = q == std::string_view::npos ? std::string_view{} : target.substr(q + 1);
    out.version_minor = minor;

    // --- nagłówki -----------------------------------------------------------
    std::size_t host_count = 0;
    int cl_error = 0;
    bool has_cl = false;
    bool has_te = false;
    bool conn_close = false;
    bool conn_keep_alive = false;
    content_length = 0;

    std::size_t cursor = line_end + 2;
    const std::size_t end = head.size() - 2;  // przed pustym wierszem kończącym
    while (cursor < end) {
        const std::size_t nl = head.find("\r\n"sv, cursor);
        const std::string_view hl = head.substr(cursor, nl - cursor);
        cursor = nl + 2;

        if (hl.empty() || is_ows(hl.front())) return st::kBadRequest;  // obs-fold / wiodąca spacja
        const auto colon = hl.find(':');
        if (colon == std::string_view::npos || colon == 0) return st::kBadRequest;
        const std::string_view name = hl.substr(0, colon);
        if (!std::all_of(name.begin(), name.end(),
                         [](char c) { return is_tchar(static_cast<unsigned char>(c)); })) {
            return st::kBadRequest;  // w tym spacja przed ':'
        }
        const std::string_view value = trim_ows(hl.substr(colon + 1));
        if (!is_valid_field_value(value)) return st::kBadRequest;

        if (out.headers.size() >= limits_.max_headers) return st::kHeaderFieldsTooLarge;
        out.headers.push_back({name, value});

        if (iequals(name, "host"sv)) {
            if (++host_count > 1 || value.empty()) return st::kBadRequest;
        } else if (iequals(name, "content-length"sv)) {
            if (has_cl) return st::kBadRequest;  // duplikat, nawet o tej samej wartości
            has_cl = true;
            cl_error = parse_content_length(value, limits_.max_body, content_length);
        } else if (iequals(name, "transfer-encoding"sv)) {
            has_te = true;
        } else if (iequals(name, "connection"sv)) {
            conn_close = conn_close || list_has_token(value, "close"sv);
            conn_keep_alive = conn_keep_alive || list_has_token(value, "keep-alive"sv);
        }
    }

    // Kolejność ma znaczenie: niejednoznaczność (CL + TE) wygrywa z innymi błędami.
    if (has_cl && has_te) return st::kBadRequest;  // ochrona przed request smuggling
    if (cl_error) return cl_error;
    if (has_te) return st::kNotImplemented;        // chunked poza zakresem
    if (minor == 1 && host_count == 0) return st::kBadRequest;

    out.keep_alive = minor == 1 ? !conn_close : conn_keep_alive;
    return 0;
}

}  // namespace nowy
