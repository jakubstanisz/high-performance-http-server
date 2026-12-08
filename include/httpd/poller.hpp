// Szkielet wygenerowany z pomocą AI (Claude).
// Weryfikacja: kompilacja (-Wall -Wextra -Wpedantic) i build Debug z ASan/UBSan.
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
    Poller();
    ~Poller();
    Poller(const Poller&) = delete;
    Poller& operator=(const Poller&) = delete;

    // Zwracają true przy sukcesie; przy błędzie ustawiony errno.
    bool add(int fd, std::uint32_t interest);
    bool mod(int fd, std::uint32_t interest);
    bool del(int fd);

    // Czeka na zdarzenia; zwraca liczbę wpisanych zdarzeń (0 = timeout, -1 = błąd).
    int wait(std::span<PollEvent> out, int timeout_ms);

private:
    [[maybe_unused]] int epfd_ = -1;  // użyte po implementacji (spike / Krok 4)
};

}  // namespace httpd
