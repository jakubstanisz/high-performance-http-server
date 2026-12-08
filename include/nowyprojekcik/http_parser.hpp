// Szkielet wygenerowany z pomocą AI (Claude).
// Weryfikacja: kompilacja i build Debug z ASan/UBSan.
#pragma once

#include <cstddef>
#include <span>
#include <string_view>
#include <vector>

namespace nowy {

enum class ParseStatus { NeedMore, Complete, Error };

struct HeaderView {
    std::string_view name;
    std::string_view value;
};

// Wszystkie widoki wskazują w bufor połączenia: ważne tylko do jego
// kompaktowania/realokacji (główne źródło ryzyka dangling, patrz plan).
struct Request {
    std::string_view method;
    std::string_view target;
    int version_minor = 1;  // HTTP/1.<minor>
    std::vector<HeaderView> headers;
    std::span<const char> body;
};

struct ParseResult {
    ParseStatus status = ParseStatus::NeedMore;
    std::size_t consumed = 0;  // ile bajtów zajęło kompletne żądanie
    int http_error = 0;        // np. 400/413/431/501 gdy status == Error
};

// Inkrementalny parser HTTP/1.1, zero-copy. Chunked poza zakresem na start.
class HttpParser {
public:
    ParseResult parse(std::span<const char> input, Request& out);
};

}  // namespace nowy
