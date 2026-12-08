// Szkielet wygenerowany z pomocą AI (Claude).
// Weryfikacja: kompilacja + uruchomienie w buildzie Debug z ASan/UBSan.
// Test-zaślepka: sprawdza tylko, że biblioteka rdzeniowa linkuje się z GoogleTest.
#include <gtest/gtest.h>

#include "httpd/http_parser.hpp"

TEST(Smoke, ParserStubReportsNeedMore) {
    httpd::HttpParser parser;
    httpd::Request req;
    const auto result = parser.parse({}, req);
    EXPECT_EQ(result.status, httpd::ParseStatus::NeedMore);
}
