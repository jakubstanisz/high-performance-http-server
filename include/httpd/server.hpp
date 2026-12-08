// Szkielet wygenerowany z pomocą AI (Claude).
// Weryfikacja: kompilacja i build Debug z ASan/UBSan.
#pragma once

#include <cstddef>
#include <cstdint>

namespace httpd {

struct ServerConfig {
    std::uint16_t port = 8080;
    std::size_t workers = 4;
};

// Wątek akceptujący + N workerów (każdy z własnym Poller i Waker).
// Acceptor przekazuje fd round-robin przez kolejkę per worker + Waker.
class Server {
public:
    explicit Server(ServerConfig cfg) : cfg_(cfg) {}

    void run();           // blokuje do request_stop()
    void request_stop();  // bezpieczne z innego wątku / handlera sygnału

private:
    ServerConfig cfg_;
};

}  // namespace httpd
