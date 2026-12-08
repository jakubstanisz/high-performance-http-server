// Szkielet wygenerowany z pomocą AI (Claude).
// Weryfikacja: kompilacja (-Wall -Wextra -Wpedantic) i build Debug z ASan/UBSan.
#include "nowyprojekcik/waker.hpp"

namespace nowy {

// TODO(Krok 4): pipe + O_NONBLOCK + FD_CLOEXEC (pipe2 nie istnieje na macOS).
Waker::Waker() = default;
Waker::~Waker() = default;  // TODO: close obu końców

void Waker::wake() {}   // TODO: write(fds_[1], "x", 1), EAGAIN ignorowane
void Waker::drain() {}  // TODO: read w pętli do EAGAIN

}  // namespace nowy
