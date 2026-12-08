// Napisane z pomocą AI (Claude).
// Weryfikacja: testy jednostkowe (tests/waker_test.cpp), build Debug z ASan/UBSan.
#pragma once

namespace httpd {

// Wybudza wątek śpiący w Poller::wait. Oparty na pipe (bez eventfd): oba końce
// nieblokujące i CLOEXEC. Czytelny koniec (get_fd) rejestrujemy w Pollerze
// workera; wake() może wołać dowolny wątek.
class Waker {
public:
    Waker();   // rzuca std::system_error, gdy nie uda się utworzyć pipe'a
    ~Waker();  // zamyka oba deskryptory
    Waker(const Waker&) = delete;
    Waker& operator=(const Waker&) = delete;

    // Deskryptor do odczytu, który trafia do pollera.
    int get_fd() const noexcept { return fds_[0]; }

    // Thread-safe. Zapisuje 1 bajt. Pełny pipe (EAGAIN) oznacza, że wybudzenie
    // już czeka, więc nie jest błędem. Nigdy nie blokuje.
    void wake() noexcept;

    // Woła wybudzony wątek: opróżnia pipe do EAGAIN, żeby poller (level-triggered)
    // nie zgłaszał gotowości w kółko.
    void drain() noexcept;

private:
    int fds_[2] = {-1, -1};
};

}  // namespace httpd
