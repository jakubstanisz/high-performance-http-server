// Napisane z pomocą AI (Claude).
// Weryfikacja: uruchomione ręcznie (curl, SIGINT) oraz testy integracyjne Servera.
#include <signal.h>

#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <string>
#include <thread>

#include "httpd/server.hpp"

namespace {

std::atomic<httpd::Server*> g_server{nullptr};

// request_stop() = atomic + write(2): bezpieczne w handlerze sygnału.
void on_signal(int) {
    const int saved = errno;
    if (auto* s = g_server.load()) s->request_stop();
    errno = saved;
}

void usage(const char* argv0) {
    std::fprintf(stderr, "usage: %s [--port N] [--workers N] [--bind ADDR]\n", argv0);
}

}  // namespace

int main(int argc, char** argv) {
    httpd::ServerConfig cfg;
    const unsigned hw = std::thread::hardware_concurrency();
    cfg.workers = hw > 0 ? hw : 4;

    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        const bool has_value = i + 1 < argc;
        if (a == "--port" && has_value) {
            cfg.port = static_cast<std::uint16_t>(std::strtoul(argv[++i], nullptr, 10));
        } else if (a == "--workers" && has_value) {
            cfg.workers = std::strtoul(argv[++i], nullptr, 10);
        } else if (a == "--bind" && has_value) {
            cfg.bind_address = argv[++i];
        } else {
            usage(argv[0]);
            return a == "--help" ? 0 : 2;
        }
    }

    try {
        httpd::Server server(cfg);
        server.bind();
        g_server.store(&server);

        struct sigaction sa{};
        sa.sa_handler = on_signal;
        sigemptyset(&sa.sa_mask);
        ::sigaction(SIGINT, &sa, nullptr);
        ::sigaction(SIGTERM, &sa, nullptr);

        std::printf("httpd: listening on %s:%u with %zu worker(s)\n", cfg.bind_address.c_str(),
                    static_cast<unsigned>(server.port()), cfg.workers);
        std::fflush(stdout);

        server.run();  // wraca po SIGINT/SIGTERM, po zamknięciu listenera i dołączeniu workerów
        g_server.store(nullptr);
        std::printf("httpd: stopped\n");
    } catch (const std::exception& e) {
        std::fprintf(stderr, "httpd: fatal: %s\n", e.what());
        return 1;
    }
    return 0;
}
