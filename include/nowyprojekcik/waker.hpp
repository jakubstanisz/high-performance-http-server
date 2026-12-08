// Szkielet wygenerowany z pomocą AI (Claude).
// Weryfikacja: kompilacja i build Debug z ASan/UBSan.
#pragma once

namespace nowy {

// Wybudza wątek śpiący w Poller::wait. Oparty na pipe (bez eventfd, także pod
// #ifdef): oba końce nieblokujące i CLOEXEC. Czytelny koniec rejestrujemy w
// Pollerze workera, wake() może wołać dowolny wątek.
class Waker {
public:
    Waker();
    ~Waker();
    Waker(const Waker&) = delete;
    Waker& operator=(const Waker&) = delete;

    int read_fd() const noexcept { return fds_[0]; }

    void wake();   // thread-safe; zapis 1 bajtu, EAGAIN ignorowane (pipe pełny = już obudzony)
    void drain();  // woła wybudzony worker; opróżnia pipe do EAGAIN

private:
    int fds_[2] = {-1, -1};
};

}  // namespace nowy
