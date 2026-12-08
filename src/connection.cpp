// Szkielet wygenerowany z pomocą AI (Claude).
// Weryfikacja: kompilacja (-Wall -Wextra -Wpedantic) i build Debug z ASan/UBSan.
#include "nowyprojekcik/connection.hpp"

namespace nowy {

Connection::~Connection() = default;  // TODO: close(fd_)

bool Connection::on_readable() { return true; }  // TODO(Krok 4/5)
bool Connection::on_writable() { return true; }  // TODO(Krok 4/5)

}  // namespace nowy
