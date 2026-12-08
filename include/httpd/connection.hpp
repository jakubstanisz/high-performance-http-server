// Napisane z pomocą AI (Claude).
// Weryfikacja: testy jednostkowe (tests/connection_test.cpp) na socketpair,
// build Debug z ASan/UBSan oraz TSan.
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

#include "httpd/http_parser.hpp"

namespace httpd {

namespace http_status {
inline constexpr int kOk = 200;
inline constexpr int kRequestTimeout = 408;
inline constexpr int kInternalServerError = 500;
}  // namespace http_status

// Odpowiedź budowana przez handler. Body nigdy nie jest kopiowane do bufora
// nagłówków: Connection wysyła nagłówki i body jednym writev (scatter-gather).
class Response {
public:
    Response() = default;
    Response(const Response&) = delete;
    Response& operator=(const Response&) = delete;

    int status = http_status::kOk;
    std::string_view content_type = "text/plain";  // musi żyć do końca wysyłki (np. literał)

    // Body należące do odpowiedzi (przenoszone, bez kopii).
    void set_body(std::string body);

    // Body NIEposiadane: dane muszą pozostać ważne do pełnego wysłania odpowiedzi.
    // Dozwolone: literały/statyczne bufory ORAZ widoki na dane żądania (bufor
    // odczytu nie jest kompaktowany ani realokowany, dopóki odpowiedź nie wyjdzie).
    void set_body_view(std::string_view body);

    std::string_view body() const noexcept { return body_; }
    void reset();

private:
    std::string owned_;
    std::string_view body_;
};

struct ConnectionLimits {
    std::size_t initial_read_buffer = 4 * 1024;
    // Bezczynny bufor większy niż to jest zwalniany do initial_read_buffer.
    std::size_t shrink_threshold = 64 * 1024;
    ParserLimits parser{};
};

enum class Outcome {
    Open,    // połączenie żyje; sprawdź interest()
    Closed,  // zakończone: wyrejestruj fd z pollera i zniszcz Connection
};

// Co robi połączenie; podpowiedź dla timing wheel (jaki timeout zastosować).
enum class Phase {
    Idle,             // brak żądania w toku (np. keep-alive między żądaniami)
    ReadingRequest,   // część żądania już przyszła, czekamy na resztę
    WritingResponse,  // odpowiedź nie wyszła w całości (wolny odbiorca)
    Closed,
};

// Stan jednego gniazda. Należy do dokładnie jednego workera (bez mutexów).
//
// Kontrakt z pętlą zdarzeń (level-triggered):
//  * Rejestrujemy fd() z interest(). Po KAŻDYM wywołaniu on_*() porównaj interest()
//    z zarejestrowanym i w razie zmiany zrób Poller::mod.
//  * Outcome::Closed => Poller::del(fd()), potem zniszczenie obiektu. fd jest
//    zamykany dopiero w destruktorze, więc del() ma jeszcze poprawny deskryptor.
//  * Zdarzenia kHangup/kError z pollera => po prostu zniszcz połączenie.
//  * SIGPIPE: na macOS wyłączamy per-socket (SO_NOSIGPIPE); na Linuksie proces musi
//    mieć signal(SIGPIPE, SIG_IGN) (writev nie przyjmuje MSG_NOSIGNAL).
class Connection {
public:
    using Handler = std::function<void(const Request&, Response&)>;

    // Przejmuje własność fd. `handler` musi przeżyć połączenie (należy do Servera).
    // Ustawia O_NONBLOCK i TCP_NODELAY (błędy ignorowane: np. AF_UNIX w testach).
    Connection(int fd, const Handler& handler, ConnectionLimits limits = {});
    ~Connection();
    Connection(const Connection&) = delete;
    Connection& operator=(const Connection&) = delete;

    int fd() const noexcept { return fd_; }

    // Maska poll_event:: o którą rejestrujemy fd:
    //  kReadable - czekamy na żądanie; kWritable - odpowiedź czeka na miejsce w gnieździe
    //  (WTEDY NIE CZYTAMY nowych danych: backpressure); 0 - połączenie zamknięte.
    std::uint32_t interest() const noexcept;

    Phase phase() const noexcept;

    Outcome on_readable();
    Outcome on_writable();

    // Hook dla timing wheel (sam wheel powstanie później). Bezczynne połączenie lub
    // wolny odbiorca => zamknięcie; żądanie niedokończone w terminie => 408 i zamknięcie.
    Outcome on_timeout();

    // Do testów i monitoringu pamięci.
    std::size_t read_buffer_capacity() const noexcept { return buf_.size(); }

private:
    enum class State { Reading, Writing, Closed };
    enum class FlushResult { Done, WouldBlock, Error };

    Outcome advance();  // maszyna stanów: dopóki można, parsuj/odpowiadaj/zapisuj
    void handle_request();
    void start_error(int status);
    void begin_response(bool keep_alive, bool head_only);
    FlushResult flush();
    void compact_idle();
    Outcome close_now() noexcept;

    int fd_;
    const Handler& handler_;
    ConnectionLimits limits_;
    std::size_t max_buffer_;
    HttpParser parser_;
    State state_ = State::Reading;

    // Odczyt: buf_[parse_off_, len_) = bajty jeszcze nieskonsumowane przez parser.
    // Kompaktujemy WYŁĄCZNIE w punkcie bezczynności (parser świeży, odpowiedź wysłana).
    std::vector<char> buf_;
    std::size_t len_ = 0;
    std::size_t parse_off_ = 0;
    Request request_;  // widoki w buf_; ważne do końca wysyłki odpowiedzi

    // Zapis: head_ + body odpowiedzi wysyłane jednym writev, bez sklejania w jeden bufor.
    Response response_;
    std::string head_;
    bool send_body_ = true;
    std::size_t sent_ = 0;   // bajty już wysłane (head_ + body)
    std::size_t total_ = 0;  // head_.size() + długość body do wysłania
    bool close_after_write_ = false;
};

}  // namespace httpd
