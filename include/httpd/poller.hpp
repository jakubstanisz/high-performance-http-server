// Napisane z pomocą AI (Claude).
// Weryfikacja: testy jednostkowe (tests/poller_test.cpp), build Debug z ASan/UBSan oraz TSan.
#pragma once

#include <cstdint>
#include <span>

namespace httpd {

// Maski zdarzeń niezależne od backendu. Reszta kodu nie widzi <sys/epoll.h>.
namespace poll_event {
inline constexpr std::uint32_t kReadable = 1u << 0;
inline constexpr std::uint32_t kWritable = 1u << 1;
inline constexpr std::uint32_t kError    = 1u << 2;
inline constexpr std::uint32_t kHangup   = 1u << 3;
}  // namespace poll_event

struct PollEvent {
    int fd = -1;
    std::uint32_t events = 0;  // maska z poll_event::
};

// Cienka abstrakcja nad epoll (natywny na Linuksie, epoll-shim na macOS).
// Domyślnie level-triggered. Edge-triggered dopiero jako osobny commit perf:.
// Jeden Poller = jeden wątek (bez synchronizacji wewnątrz).
class Poller {
public:
    Poller();   // rzuca std::system_error, gdy epoll_create1 się nie powiedzie
    ~Poller();
    Poller(const Poller&) = delete;
    Poller& operator=(const Poller&) = delete;

    // `interest` to maska kReadable/kWritable. kError i kHangup są raportowane zawsze.
    // Zwracają true przy sukcesie; przy błędzie ustawiony errno (np. EEXIST, ENOENT).
    bool add(int fd, std::uint32_t interest);
    bool mod(int fd, std::uint32_t interest);
    bool del(int fd);

    // Czeka na zdarzenia (timeout_ms < 0 = bez limitu). Zwraca liczbę wpisanych zdarzeń:
    // 0 = timeout lub przerwanie sygnałem (EINTR), -1 = błąd (errno). Jednorazowo
    // zwraca co najwyżej out.size() zdarzeń (reszta wróci przy kolejnym wait: LT).
    int wait(std::span<PollEvent> out, int timeout_ms);

private:
    int epfd_ = -1;
};

}  // namespace httpd
