// Napisane z pomocą AI (Claude).
// Weryfikacja: uruchomione w buildzie Debug z ASan/UBSan. Testy podające dane
// po 1 bajcie kopiują bufor do rosnącego std::string (wymuszona realokacja), więc
// ASan wyłapałby każdy widok wskazujący w zwolnioną pamięć.
#include <gtest/gtest.h>

#include <string>
#include <string_view>

#include "nowyprojekcik/http_parser.hpp"

namespace {

using nowy::HttpParser;
using nowy::ParseResult;
using nowy::ParserLimits;
using nowy::ParseStatus;
using nowy::Request;
namespace st = nowy::http_status;

std::span<const char> as_span(std::string_view s) { return {s.data(), s.size()}; }

// Parsuje cały bufor naraz. `s` musi żyć tak długo jak Request.
ParseResult parse_once(std::string_view s, Request& req, ParserLimits lim = {}) {
    HttpParser p(lim);
    return p.parse(as_span(s), req);
}

// Podaje dane po 1 bajcie do ROSNĄCEGO bufora (realokacje). Zatrzymuje się na
// pierwszym statusie innym niż NeedMore. `fed` = ile bajtów podano.
ParseResult feed_bytewise(HttpParser& p, std::string_view full, std::string& acc, Request& req,
                          std::size_t* fed) {
    ParseResult r;
    for (std::size_t i = 0; i < full.size(); ++i) {
        acc.push_back(full[i]);
        r = p.parse(as_span(acc), req);
        if (fed) *fed = i + 1;
        if (r.status != ParseStatus::NeedMore) return r;
    }
    return r;
}

std::string body_of(const Request& r) { return std::string(r.body.data(), r.body.size()); }

bool points_into(std::string_view v, std::string_view buf) {
    return v.data() >= buf.data() && v.data() + v.size() <= buf.data() + buf.size();
}

constexpr std::string_view kSimpleGet = "GET /index.html HTTP/1.1\r\nHost: example.com\r\n\r\n";
constexpr std::string_view kPost =
    "POST /submit?a=1&b=2 HTTP/1.1\r\nHost: example.com\r\nContent-Length: 11\r\n\r\nhello world";

// Małe limity => krótkie wejścia w testach limitów.
ParserLimits tiny() { return ParserLimits{.max_request_line = 32, .max_headers = 3, .max_header_bytes = 64, .max_body = 10}; }

}  // namespace

// ---------------------------------------------------------------- poprawne

TEST(HttpParser, EmptyInputNeedsMore) {
    Request req;
    EXPECT_EQ(parse_once("", req).status, ParseStatus::NeedMore);
}

TEST(HttpParser, SimpleGet) {
    Request req;
    const auto r = parse_once(kSimpleGet, req);
    ASSERT_EQ(r.status, ParseStatus::Complete);
    EXPECT_EQ(r.consumed, kSimpleGet.size());
    EXPECT_EQ(req.method, "GET");
    EXPECT_EQ(req.target, "/index.html");
    EXPECT_EQ(req.path, "/index.html");
    EXPECT_EQ(req.query, "");
    EXPECT_EQ(req.version_minor, 1);
    EXPECT_TRUE(req.keep_alive);
    ASSERT_EQ(req.headers.size(), 1u);
    EXPECT_EQ(req.headers[0].name, "Host");
    EXPECT_EQ(req.headers[0].value, "example.com");
    EXPECT_TRUE(req.body.empty());
}

TEST(HttpParser, PostWithBody) {
    Request req;
    const auto r = parse_once(kPost, req);
    ASSERT_EQ(r.status, ParseStatus::Complete);
    EXPECT_EQ(r.consumed, kPost.size());
    EXPECT_EQ(req.method, "POST");
    EXPECT_EQ(req.path, "/submit");
    EXPECT_EQ(req.query, "a=1&b=2");
    EXPECT_EQ(body_of(req), "hello world");
}

TEST(HttpParser, AllSupportedMethods) {
    for (const char* m : {"GET", "HEAD", "POST", "PUT", "DELETE"}) {
        const std::string s = std::string(m) + " / HTTP/1.1\r\nHost: h\r\n\r\n";
        Request req;
        const auto r = parse_once(s, req);
        EXPECT_EQ(r.status, ParseStatus::Complete) << m;
        EXPECT_EQ(req.method, m);
    }
}

TEST(HttpParser, ZeroContentLength) {
    constexpr std::string_view s = "POST / HTTP/1.1\r\nHost: h\r\nContent-Length: 0\r\n\r\n";
    Request req;
    const auto r = parse_once(s, req);
    ASSERT_EQ(r.status, ParseStatus::Complete);
    EXPECT_EQ(r.consumed, s.size());
    EXPECT_TRUE(req.body.empty());
}

TEST(HttpParser, Http10WithoutHostIsFine) {
    Request req;
    const auto r = parse_once("GET / HTTP/1.0\r\n\r\n", req);
    ASSERT_EQ(r.status, ParseStatus::Complete);
    EXPECT_EQ(req.version_minor, 0);
    EXPECT_FALSE(req.keep_alive);
}

TEST(HttpParser, KeepAliveRules) {
    struct Case { std::string_view req; bool keep_alive; };
    const Case cases[] = {
        {"GET / HTTP/1.1\r\nHost: h\r\n\r\n", true},
        {"GET / HTTP/1.1\r\nHost: h\r\nConnection: close\r\n\r\n", false},
        {"GET / HTTP/1.1\r\nHost: h\r\nConnection: Keep-Alive, CLOSE\r\n\r\n", false},
        {"GET / HTTP/1.0\r\n\r\n", false},
        {"GET / HTTP/1.0\r\nConnection: keep-alive\r\n\r\n", true},
    };
    for (const auto& c : cases) {
        Request req;
        ASSERT_EQ(parse_once(c.req, req).status, ParseStatus::Complete) << c.req;
        EXPECT_EQ(req.keep_alive, c.keep_alive) << c.req;
    }
}

TEST(HttpParser, HeaderValuesTrimmedAndNamesCaseInsensitive) {
    constexpr std::string_view s =
        "GET / HTTP/1.1\r\nHOST:   example.com \t\r\nX-Empty:\r\nX-Tab:\tv\t\r\n\r\n";
    Request req;
    ASSERT_EQ(parse_once(s, req).status, ParseStatus::Complete);
    EXPECT_EQ(req.find_header("host"), "example.com");
    EXPECT_EQ(req.find_header("X-EMPTY"), "");
    EXPECT_EQ(req.find_header("x-tab"), "v");
    EXPECT_FALSE(req.find_header("missing").has_value());
}

TEST(HttpParser, ViewsPointIntoInputBuffer) {
    const std::string buf(kPost);
    Request req;
    ASSERT_EQ(parse_once(buf, req).status, ParseStatus::Complete);
    EXPECT_TRUE(points_into(req.method, buf));
    EXPECT_TRUE(points_into(req.target, buf));
    EXPECT_TRUE(points_into(req.path, buf));
    EXPECT_TRUE(points_into(req.query, buf));
    for (const auto& h : req.headers) {
        EXPECT_TRUE(points_into(h.name, buf));
        EXPECT_TRUE(points_into(h.value, buf));
    }
    EXPECT_TRUE(points_into({req.body.data(), req.body.size()}, buf));
}

TEST(HttpParser, PipelinedRequests) {
    const std::string two = std::string(kSimpleGet) + std::string(kPost);
    HttpParser p;
    Request req;
    auto r1 = p.parse(as_span(two), req);
    ASSERT_EQ(r1.status, ParseStatus::Complete);
    EXPECT_EQ(r1.consumed, kSimpleGet.size());
    EXPECT_EQ(req.method, "GET");

    const std::string_view rest = std::string_view(two).substr(r1.consumed);
    auto r2 = p.parse(as_span(rest), req);
    ASSERT_EQ(r2.status, ParseStatus::Complete);
    EXPECT_EQ(r2.consumed, kPost.size());
    EXPECT_EQ(req.method, "POST");
    EXPECT_EQ(req.headers.size(), 2u);  // stare nagłówki nie zostały
    EXPECT_EQ(body_of(req), "hello world");
}

TEST(HttpParser, ParserReusableAfterError) {
    HttpParser p;
    Request req;
    EXPECT_EQ(p.parse(as_span("garbage\r\n\r\n"), req).status, ParseStatus::Error);
    EXPECT_EQ(p.parse(as_span(kSimpleGet), req).status, ParseStatus::Complete);
}

// -------------------------------------------------------------------- błędy

struct ErrCase {
    std::string_view name;
    std::string_view request;
    int code;
};

TEST(HttpParser, MalformedRequestsAreRejected) {
    const ErrCase cases[] = {
        // request line
        {"no version", "GET /\r\nHost: h\r\n\r\n", st::kBadRequest},
        {"double space", "GET  / HTTP/1.1\r\nHost: h\r\n\r\n", st::kBadRequest},
        {"trailing space", "GET / HTTP/1.1 \r\nHost: h\r\n\r\n", st::kBadRequest},
        {"empty line", "\r\n\r\n", st::kBadRequest},
        {"target without slash", "GET index HTTP/1.1\r\nHost: h\r\n\r\n", st::kBadRequest},
        {"control char in target", "GET /a\x01 HTTP/1.1\r\nHost: h\r\n\r\n", st::kBadRequest},
        {"bad method char", "G@T / HTTP/1.1\r\nHost: h\r\n\r\n", st::kBadRequest},
        {"short version", "GET / HTTP/1\r\nHost: h\r\n\r\n", st::kBadRequest},
        {"lowercase http", "GET / http/1.1\r\nHost: h\r\n\r\n", st::kBadRequest},
        {"version http/2", "GET / HTTP/2.0\r\nHost: h\r\n\r\n", st::kVersionNotSupported},
        {"version 1.2", "GET / HTTP/1.2\r\nHost: h\r\n\r\n", st::kVersionNotSupported},
        {"unknown method", "PATCH / HTTP/1.1\r\nHost: h\r\n\r\n", st::kNotImplemented},
        {"lowercase method", "get / HTTP/1.1\r\nHost: h\r\n\r\n", st::kNotImplemented},
        // Host
        {"missing host", "GET / HTTP/1.1\r\n\r\n", st::kBadRequest},
        {"empty host", "GET / HTTP/1.1\r\nHost:\r\n\r\n", st::kBadRequest},
        {"duplicate host", "GET / HTTP/1.1\r\nHost: a\r\nHost: b\r\n\r\n", st::kBadRequest},
        // nagłówki
        {"no colon", "GET / HTTP/1.1\r\nHost: h\r\nBroken\r\n\r\n", st::kBadRequest},
        {"empty name", "GET / HTTP/1.1\r\nHost: h\r\n: v\r\n\r\n", st::kBadRequest},
        {"space before colon", "GET / HTTP/1.1\r\nHost : h\r\n\r\n", st::kBadRequest},
        {"obs-fold", "GET / HTTP/1.1\r\nHost: h\r\n  continued\r\n\r\n", st::kBadRequest},
        {"leading space name", "GET / HTTP/1.1\r\n Host: h\r\n\r\n", st::kBadRequest},
        {"bare LF in value", "GET / HTTP/1.1\r\nHost: h\r\nX: a\nb\r\n\r\n", st::kBadRequest},
        {"control char in value", "GET / HTTP/1.1\r\nHost: h\r\nX: a\x01\r\n\r\n", st::kBadRequest},
        {"bad name char", "GET / HTTP/1.1\r\nHost: h\r\nX(Y): v\r\n\r\n", st::kBadRequest},
        // Content-Length / Transfer-Encoding
        {"CL non-digit", "POST / HTTP/1.1\r\nHost: h\r\nContent-Length: 12a\r\n\r\n", st::kBadRequest},
        {"CL negative", "POST / HTTP/1.1\r\nHost: h\r\nContent-Length: -1\r\n\r\n", st::kBadRequest},
        {"CL plus", "POST / HTTP/1.1\r\nHost: h\r\nContent-Length: +5\r\n\r\n", st::kBadRequest},
        {"CL empty", "POST / HTTP/1.1\r\nHost: h\r\nContent-Length:\r\n\r\n", st::kBadRequest},
        {"CL duplicate same", "POST / HTTP/1.1\r\nHost: h\r\nContent-Length: 1\r\nContent-Length: 1\r\n\r\nx",
         st::kBadRequest},
        {"CL duplicate differ", "POST / HTTP/1.1\r\nHost: h\r\nContent-Length: 1\r\nContent-Length: 2\r\n\r\nx",
         st::kBadRequest},
        {"CL and TE (smuggling)",
         "POST / HTTP/1.1\r\nHost: h\r\nContent-Length: 4\r\nTransfer-Encoding: chunked\r\n\r\n0\r\n\r\n",
         st::kBadRequest},
        {"TE and CL (other order)",
         "POST / HTTP/1.1\r\nHost: h\r\nTransfer-Encoding: chunked\r\nContent-Length: 4\r\n\r\n0\r\n\r\n",
         st::kBadRequest},
        {"CL and TE, CL too large wins as 400",
         "POST / HTTP/1.1\r\nHost: h\r\nContent-Length: 99999999999\r\nTransfer-Encoding: chunked\r\n\r\n",
         st::kBadRequest},
        {"chunked not implemented", "POST / HTTP/1.1\r\nHost: h\r\nTransfer-Encoding: chunked\r\n\r\n",
         st::kNotImplemented},
    };
    for (const auto& c : cases) {
        SCOPED_TRACE(std::string(c.name));
        Request req;
        const auto r = parse_once(c.request, req);
        EXPECT_EQ(r.status, ParseStatus::Error);
        EXPECT_EQ(r.http_error, c.code);
    }
}

TEST(HttpParser, MalformedRequestsFedByteByByteGiveSameError) {
    // Ten sam wynik niezależnie od tego, jak dane są pocięte.
    const ErrCase cases[] = {
        {"missing host", "GET / HTTP/1.1\r\n\r\n", st::kBadRequest},
        {"CL and TE", "POST / HTTP/1.1\r\nHost: h\r\nContent-Length: 4\r\nTransfer-Encoding: chunked\r\n\r\n",
         st::kBadRequest},
        {"unknown method", "PATCH / HTTP/1.1\r\nHost: h\r\n\r\n", st::kNotImplemented},
        {"obs-fold", "GET / HTTP/1.1\r\nHost: h\r\n  x\r\n\r\n", st::kBadRequest},
    };
    for (const auto& c : cases) {
        SCOPED_TRACE(std::string(c.name));
        HttpParser p;
        Request req;
        std::string acc;
        const auto r = feed_bytewise(p, c.request, acc, req, nullptr);
        EXPECT_EQ(r.status, ParseStatus::Error);
        EXPECT_EQ(r.http_error, c.code);
    }
}

// ------------------------------------------------------------------- limity

TEST(HttpParserLimits, RequestLineAtLimitOkAndOverLimit414) {
    // Linia ma dokładnie `n` znaków: "GET /" (5) + "a"*(n-5) + " HTTP/1.1" (9).
    const auto make = [](std::size_t n) {
        return "GET /" + std::string(n - 14, 'a') + " HTTP/1.1\r\nHost: h\r\n\r\n";
    };
    Request req;
    const std::string ok = make(32);
    EXPECT_EQ(parse_once(ok, req, tiny()).status, ParseStatus::Complete);
    const std::string too_long = make(33);
    const auto r = parse_once(too_long, req, tiny());
    EXPECT_EQ(r.status, ParseStatus::Error);
    EXPECT_EQ(r.http_error, st::kUriTooLong);
}

TEST(HttpParserLimits, RequestLineWithoutTerminatorIs414NotUnboundedBuffering) {
    HttpParser p(tiny());
    Request req;
    std::string acc;
    std::size_t fed = 0;
    const std::string endless = "GET /" + std::string(1000, 'a');  // nigdy nie ma CRLF
    const auto r = feed_bytewise(p, endless, acc, req, &fed);
    EXPECT_EQ(r.status, ParseStatus::Error);
    EXPECT_EQ(r.http_error, st::kUriTooLong);
    EXPECT_LE(fed, tiny().max_request_line + 2);  // odcięte zaraz po przekroczeniu
}

TEST(HttpParserLimits, HeaderCount) {
    Request req;
    const std::string three = "GET / HTTP/1.1\r\nHost: h\r\nA: 1\r\nB: 2\r\n\r\n";
    EXPECT_EQ(parse_once(three, req, tiny()).status, ParseStatus::Complete);
    const std::string four = "GET / HTTP/1.1\r\nHost: h\r\nA: 1\r\nB: 2\r\nC: 3\r\n\r\n";
    const auto r = parse_once(four, req, tiny());
    EXPECT_EQ(r.status, ParseStatus::Error);
    EXPECT_EQ(r.http_error, st::kHeaderFieldsTooLarge);
}

TEST(HttpParserLimits, HeaderBytes) {
    Request req;
    // Blok nagłówków = "Host: h\r\n" (9) + "X: " + v + "\r\n".
    const auto make = [](std::size_t value_len) {
        return "GET / HTTP/1.1\r\nHost: h\r\nX: " + std::string(value_len, 'v') + "\r\n\r\n";
    };
    const std::string at_limit = make(64 - 9 - 3 - 2);  // dokładnie 64 bajty bloku
    EXPECT_EQ(parse_once(at_limit, req, tiny()).status, ParseStatus::Complete);
    const std::string over = make(64 - 9 - 3 - 2 + 1);
    const auto r = parse_once(over, req, tiny());
    EXPECT_EQ(r.status, ParseStatus::Error);
    EXPECT_EQ(r.http_error, st::kHeaderFieldsTooLarge);
}

TEST(HttpParserLimits, HeaderBlockWithoutTerminatorIs431) {
    HttpParser p(tiny());
    Request req;
    std::string acc;
    std::size_t fed = 0;
    const std::string endless = "GET / HTTP/1.1\r\n" + std::string(2000, 'h');  // brak CRLFCRLF
    const auto r = feed_bytewise(p, endless, acc, req, &fed);
    EXPECT_EQ(r.status, ParseStatus::Error);
    EXPECT_EQ(r.http_error, st::kHeaderFieldsTooLarge);
    EXPECT_LT(fed, 200u);  // odcięte zaraz po przekroczeniu, nie po 2000 bajtach
}

TEST(HttpParserLimits, BodyLimit) {
    Request req;
    const std::string ok = "POST / HTTP/1.1\r\nHost: h\r\nContent-Length: 10\r\n\r\n0123456789";
    EXPECT_EQ(parse_once(ok, req, tiny()).status, ParseStatus::Complete);

    // Odrzucamy po nagłówkach, BEZ czekania na body.
    const std::string over = "POST / HTTP/1.1\r\nHost: h\r\nContent-Length: 11\r\n\r\n";
    const auto r = parse_once(over, req, tiny());
    EXPECT_EQ(r.status, ParseStatus::Error);
    EXPECT_EQ(r.http_error, st::kPayloadTooLarge);
}

TEST(HttpParserLimits, HugeContentLengthIs413NotOverflow) {
    Request req;
    for (const char* v : {"99999999999999999999999999", "18446744073709551616", "9223372036854775808"}) {
        const std::string s = std::string("POST / HTTP/1.1\r\nHost: h\r\nContent-Length: ") + v + "\r\n\r\n";
        const auto r = parse_once(s, req);
        EXPECT_EQ(r.status, ParseStatus::Error) << v;
        EXPECT_EQ(r.http_error, st::kPayloadTooLarge) << v;
    }
}

TEST(HttpParserLimits, LeadingZerosInContentLengthAreFine) {
    Request req;
    const std::string s = "POST / HTTP/1.1\r\nHost: h\r\nContent-Length: 0000000000000000000005\r\n\r\nabcde";
    ASSERT_EQ(parse_once(s, req).status, ParseStatus::Complete);
    EXPECT_EQ(body_of(req), "abcde");
}

TEST(HttpParserLimits, DefaultLimits) {
    Request req;
    {
        const std::string s = "GET /" + std::string(9000, 'a') + " HTTP/1.1\r\nHost: h\r\n\r\n";
        const auto r = parse_once(s, req);
        EXPECT_EQ(r.http_error, st::kUriTooLong);
    }
    {
        std::string s = "GET / HTTP/1.1\r\nHost: h\r\n";
        for (int i = 0; i < 100; ++i) s += "X" + std::to_string(i) + ": v\r\n";  // + Host = 101
        s += "\r\n";
        const auto r = parse_once(s, req);
        EXPECT_EQ(r.http_error, st::kHeaderFieldsTooLarge);
    }
    {
        const std::string s = "GET / HTTP/1.1\r\nHost: h\r\nX: " + std::string(33 * 1024, 'v') + "\r\n\r\n";
        const auto r = parse_once(s, req);
        EXPECT_EQ(r.http_error, st::kHeaderFieldsTooLarge);
    }
    {
        const std::string s = "POST / HTTP/1.1\r\nHost: h\r\nContent-Length: 1048577\r\n\r\n";
        const auto r = parse_once(s, req);
        EXPECT_EQ(r.http_error, st::kPayloadTooLarge);
    }
    {
        const std::string s = "POST / HTTP/1.1\r\nHost: h\r\nContent-Length: 1048576\r\n\r\n";
        EXPECT_EQ(parse_once(s, req).status, ParseStatus::NeedMore);  // dokładnie limit: czekamy na body
    }
}

// ---------------------------------------------------------- częściowe odczyty

TEST(HttpParserPartial, ByteByByteGivesNeedMoreUntilLastByte) {
    for (const std::string_view full : {kSimpleGet, kPost}) {
        HttpParser p;
        Request req;
        std::string acc;
        std::size_t fed = 0;
        const auto r = feed_bytewise(p, full, acc, req, &fed);
        ASSERT_EQ(r.status, ParseStatus::Complete);
        EXPECT_EQ(fed, full.size());  // Complete dopiero po ostatnim bajcie, nigdy wcześniej
        EXPECT_EQ(r.consumed, full.size());
        // Widoki muszą być ważne względem OSTATECZNEGO bufora (po wielu realokacjach).
        EXPECT_EQ(req.method, full.substr(0, full.find(' ')));
        EXPECT_TRUE(points_into(req.path, acc));
        EXPECT_TRUE(points_into({req.body.data(), req.body.size()}, acc));
        EXPECT_EQ(req.find_header("host"), "example.com");
    }
}

TEST(HttpParserPartial, ByteByByteResultEqualsOneShot) {
    HttpParser p;
    Request streamed;
    std::string acc;
    ASSERT_EQ(feed_bytewise(p, kPost, acc, streamed, nullptr).status, ParseStatus::Complete);

    Request once;
    ASSERT_EQ(parse_once(kPost, once).status, ParseStatus::Complete);

    EXPECT_EQ(streamed.method, once.method);
    EXPECT_EQ(streamed.target, once.target);
    EXPECT_EQ(streamed.query, once.query);
    EXPECT_EQ(streamed.headers.size(), once.headers.size());
    EXPECT_EQ(body_of(streamed), body_of(once));
}

TEST(HttpParserPartial, EverySplitPointOfPostWithBody) {
    const std::string full(kPost);
    for (std::size_t k = 1; k < full.size(); ++k) {
        SCOPED_TRACE(k);
        HttpParser p;
        Request req;
        std::string part1 = full.substr(0, k);  // kopia => inny bufor niż przy drugim wywołaniu
        ASSERT_EQ(p.parse(as_span(part1), req).status, ParseStatus::NeedMore);
        std::string whole = full;
        const auto r = p.parse(as_span(whole), req);
        ASSERT_EQ(r.status, ParseStatus::Complete);
        EXPECT_EQ(body_of(req), "hello world");
        EXPECT_TRUE(points_into(req.path, whole));
    }
}

TEST(HttpParserPartial, HeadersCompleteBodyMissingKeepsNeedMore) {
    const std::string head = "POST / HTTP/1.1\r\nHost: h\r\nContent-Length: 5\r\n\r\n";
    HttpParser p;
    Request req;
    std::string acc = head;
    EXPECT_EQ(p.parse(as_span(acc), req).status, ParseStatus::NeedMore);
    for (const char c : std::string_view("abcd")) {
        acc.push_back(c);
        EXPECT_EQ(p.parse(as_span(acc), req).status, ParseStatus::NeedMore);
    }
    acc.push_back('e');
    const auto r = p.parse(as_span(acc), req);
    ASSERT_EQ(r.status, ParseStatus::Complete);
    EXPECT_EQ(body_of(req), "abcde");
    EXPECT_EQ(r.consumed, acc.size());
}

TEST(HttpParserPartial, ExtraBytesAfterBodyAreNotConsumed) {
    const std::string s = std::string(kPost) + "GET /next";  // początek następnego żądania
    Request req;
    const auto r = parse_once(s, req);
    ASSERT_EQ(r.status, ParseStatus::Complete);
    EXPECT_EQ(r.consumed, kPost.size());
}

TEST(HttpParserPartial, CrAtEndOfBufferDoesNotConfuseLineScan) {
    // Bufor kończy się na samym '\r' (połowa CRLF) w każdym możliwym miejscu.
    const std::string full(kSimpleGet);
    for (std::size_t k = 1; k < full.size(); ++k) {
        if (full[k - 1] != '\r') continue;
        HttpParser p;
        Request req;
        const std::string head = full.substr(0, k);
        EXPECT_EQ(p.parse(as_span(head), req).status, ParseStatus::NeedMore) << k;
        EXPECT_EQ(p.parse(as_span(full), req).status, ParseStatus::Complete) << k;
    }
}
