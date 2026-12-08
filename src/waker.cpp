// Napisane z pomocą AI (Claude).
// Weryfikacja: testy jednostkowe (tests/waker_test.cpp), build Debug z ASan/UBSan.
#include "nowyprojekcik/waker.hpp"

#include <fcntl.h>
#include <unistd.h>

#include <cerrno>
#include <system_error>

namespace nowy {

namespace {

// pipe2 jest rozszerzeniem Linuksa/BSD, nie POSIX. Gdy CMake go nie wykrył
// (NOWY_HAVE_PIPE2), robimy pipe + fcntl. Różnica: w fallbacku jest krótkie
// okno między pipe() a FD_CLOEXEC, w którym fork+exec w innym wątku odziedziczyłby fd.
void make_pipe(int fds[2]) {
#ifdef NOWY_HAVE_PIPE2
    if (::pipe2(fds, O_NONBLOCK | O_CLOEXEC) != 0) {
        throw std::system_error(errno, std::generic_category(), "pipe2");
    }
#else
    if (::pipe(fds) != 0) {
        throw std::system_error(errno, std::generic_category(), "pipe");
    }
    for (int i = 0; i < 2; ++i) {
        const int fl = ::fcntl(fds[i], F_GETFL);
        if (fl < 0 || ::fcntl(fds[i], F_SETFL, fl | O_NONBLOCK) < 0 ||
            ::fcntl(fds[i], F_SETFD, FD_CLOEXEC) < 0) {
            const int err = errno;
            ::close(fds[0]);
            ::close(fds[1]);
            throw std::system_error(err, std::generic_category(), "fcntl");
        }
    }
#endif
}

}  // namespace

Waker::Waker() { make_pipe(fds_); }

Waker::~Waker() {
    ::close(fds_[0]);
    ::close(fds_[1]);
}

void Waker::wake() noexcept {
    const char b = 1;
    for (;;) {
        const ssize_t n = ::write(fds_[1], &b, 1);
        // n == 1: zapisano. EAGAIN: pipe pełny => wybudzenie już oczekuje.
        // Inny błąd: nic sensownego nie zrobimy z noexcept, odbiorca i tak
        // obudzi się przy timeoucie pollera.
        if (n >= 0 || errno != EINTR) return;
    }
}

void Waker::drain() noexcept {
    char buf[64];
    for (;;) {
        const ssize_t n = ::read(fds_[0], buf, sizeof buf);
        if (n > 0) continue;
        if (n < 0 && errno == EINTR) continue;
        return;  // 0 (EOF, nie powinno się zdarzyć), EAGAIN albo błąd
    }
}

}  // namespace nowy
