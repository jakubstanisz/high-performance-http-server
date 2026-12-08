// Szkielet wygenerowany z pomocą AI (Claude).
// Weryfikacja: kompilacja (-Wall -Wextra -Wpedantic) i build Debug z ASan/UBSan.
#include "nowyprojekcik/http_parser.hpp"

namespace nowy {

// TODO(Krok 3): request line, nagłówki, Content-Length, limity, odrzucanie
// niejednoznacznych żądań (CL + TE, zdublowany CL). Chunked poza zakresem.
ParseResult HttpParser::parse(std::span<const char>, Request&) {
    return {};  // NeedMore
}

}  // namespace nowy
