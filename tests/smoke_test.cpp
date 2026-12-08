// Szkielet wygenerowany z pomocą AI (Claude).
// Weryfikacja: kompilacja + uruchomienie w buildzie Debug z ASan/UBSan.
// Test-zaślepka: sprawdza tylko, że biblioteka rdzeniowa linkuje się z GoogleTest.
#include <gtest/gtest.h>

#include "nowyprojekcik/http_parser.hpp"

TEST(Smoke, ParserStubReportsNeedMore) {
    nowy::HttpParser parser;
    nowy::Request req;
    const auto result = parser.parse({}, req);
    EXPECT_EQ(result.status, nowy::ParseStatus::NeedMore);
}
