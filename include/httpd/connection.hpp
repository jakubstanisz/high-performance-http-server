// Szkielet wygenerowany z pomocą AI (Claude).
// Weryfikacja: kompilacja i build Debug z ASan/UBSan.
#pragma once

#include <cstddef>
#include <vector>

namespace httpd {

// Stan jednego połączenia; należy do dokładnie jednego workera (bez mutexów).
class Connection {
public:
    explicit Connection(int fd) : fd_(fd) {}
    ~Connection();
    Connection(const Connection&) = delete;
    Connection& operator=(const Connection&) = delete;

    int fd() const noexcept { return fd_; }

    // Wołane przy zdarzeniach z pollera. Zwracają false => zamknij połączenie.
    bool on_readable();  // read -> parse -> handler -> zbuduj odpowiedź
    bool on_writable();  // writev reszty odpowiedzi (częściowy zapis)

private:
    int fd_ = -1;
    std::vector<char> read_buf_;   // limit rozmiaru egzekwowany w implementacji
    std::vector<char> write_buf_;
    [[maybe_unused]] std::size_t write_off_ = 0;  // użyte po implementacji on_writable()
};

}  // namespace httpd
