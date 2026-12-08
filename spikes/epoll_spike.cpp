// Spike: sondowanie zachowania epoll (epoll-shim na macOS / natywny na Linuksie).
// Napisane z pomocą AI (Claude). Weryfikacja: uruchomienie na macOS (wyniki w
// opisie commita); oczekiwania w kolumnie "expected" to semantyka Linuksa,
// więc rozjazd na macOS = realna różnica shim vs natywny epoll, nie błąd testu.
// To kod jednorazowy (nie część serwera) i nie zawiera logiki produkcyjnej.
#include <sys/epoll.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <fcntl.h>
#include <unistd.h>

#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <thread>

#if __has_include(<sys/eventfd.h>)
#include <sys/eventfd.h>
#define HAVE_EVENTFD_H 1
#endif

namespace {

int g_fail = 0;

void report(const char* name, bool ok, const char* detail) {
    std::printf("[%s] %-34s %s\n", ok ? "PASS" : "DIFF", name, detail);
    if (!ok) ++g_fail;
}

void set_nonblock(int fd) { fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK); }

void make_pipe(int fds[2]) {
    if (pipe(fds) != 0) { std::perror("pipe"); std::exit(2); }
    for (int i = 0; i < 2; ++i) {
        set_nonblock(fds[i]);
        fcntl(fds[i], F_SETFD, FD_CLOEXEC);
    }
}

void ctl(int ep, int op, int fd, uint32_t ev) {
    epoll_event e{};
    e.events = ev;
    e.data.fd = fd;
    if (epoll_ctl(ep, op, fd, &e) != 0) { std::perror("epoll_ctl"); std::exit(2); }
}

int wait_ms(int ep, epoll_event* out, int max, int ms) { return epoll_wait(ep, out, max, ms); }

}  // namespace

int main() {
    char buf[256];
    epoll_event evs[8];

    // A. create
    int ep = epoll_create1(EPOLL_CLOEXEC);
    report("A epoll_create1(CLOEXEC)", ep >= 0, ep >= 0 ? "ok" : std::strerror(errno));
    if (ep < 0) return 2;

    // B. pipe-Waker: wybudzenie z innego wątku
    {
        int p[2]; make_pipe(p);
        ctl(ep, EPOLL_CTL_ADD, p[0], EPOLLIN);
        auto t0 = std::chrono::steady_clock::now();
        std::thread t([&] { std::this_thread::sleep_for(std::chrono::milliseconds(50)); (void)!write(p[1], "x", 1); });
        int n = wait_ms(ep, evs, 8, 2000);
        auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
        t.join();
        std::snprintf(buf, sizeof buf, "n=%d, obudzony po %lld ms (oczekiwane ~50)", n, (long long)ms);
        report("B pipe Waker wybudza epoll_wait", n == 1 && evs[0].data.fd == p[0] && ms < 500, buf);
        ctl(ep, EPOLL_CTL_DEL, p[0], 0); close(p[0]); close(p[1]);
    }

    // C. level-triggered: po częściowym odczycie nadal gotowe
    {
        int p[2]; make_pipe(p);
        ctl(ep, EPOLL_CTL_ADD, p[0], EPOLLIN);
        (void)!write(p[1], "ab", 2);
        int n1 = wait_ms(ep, evs, 8, 100);
        char c; (void)!read(p[0], &c, 1);
        int n2 = wait_ms(ep, evs, 8, 0);
        std::snprintf(buf, sizeof buf, "przed=%d, po czesciowym read=%d (expected 1,1)", n1, n2);
        report("C level-triggered", n1 == 1 && n2 == 1, buf);
        ctl(ep, EPOLL_CTL_DEL, p[0], 0); close(p[0]); close(p[1]);
    }

    // D. edge-triggered: po częściowym odczycie brak nowego zdarzenia; nowy zapis budzi
    {
        int p[2]; make_pipe(p);
        ctl(ep, EPOLL_CTL_ADD, p[0], EPOLLIN | EPOLLET);
        (void)!write(p[1], "ab", 2);
        int n1 = wait_ms(ep, evs, 8, 100);
        char c; (void)!read(p[0], &c, 1);
        int n2 = wait_ms(ep, evs, 8, 50);
        (void)!write(p[1], "c", 1);
        int n3 = wait_ms(ep, evs, 8, 100);
        std::snprintf(buf, sizeof buf, "pierwsze=%d, po czesciowym read=%d, po nowym zapisie=%d (expected 1,0,1)", n1, n2, n3);
        report("D edge-triggered", n1 == 1 && n2 == 0 && n3 == 1, buf);
        ctl(ep, EPOLL_CTL_DEL, p[0], 0); close(p[0]); close(p[1]);
    }

    // E. EPOLLOUT na pełnym/opróżnionym gnieździe
    {
        int sv[2];
        socketpair(AF_UNIX, SOCK_STREAM, 0, sv);
        set_nonblock(sv[0]); set_nonblock(sv[1]);
        ctl(ep, EPOLL_CTL_ADD, sv[0], EPOLLOUT);
        int n1 = wait_ms(ep, evs, 8, 100);
        bool out1 = n1 == 1 && (evs[0].events & EPOLLOUT);
        char big[65536]; std::memset(big, 'x', sizeof big);
        size_t total = 0; ssize_t w;
        while ((w = write(sv[0], big, sizeof big)) > 0) total += (size_t)w;
        bool eagain = w < 0 && errno == EAGAIN;
        int n2 = wait_ms(ep, evs, 8, 50);
        while (read(sv[1], big, sizeof big) > 0) {}
        int n3 = wait_ms(ep, evs, 8, 200);
        bool out3 = n3 == 1 && (evs[0].events & EPOLLOUT);
        std::snprintf(buf, sizeof buf, "start=%d, wypelnione(%zu B, EAGAIN=%d)=%d, po odczycie=%d (expected 1,0,1)", n1, total, (int)eagain, n2, n3);
        report("E EPOLLOUT cykl pelne/oproznione", out1 && eagain && n2 == 0 && out3, buf);
        ctl(ep, EPOLL_CTL_DEL, sv[0], 0); close(sv[0]); close(sv[1]);
    }

    // F. zamknięcie peera: EPOLLIN (+RDHUP/HUP), read zwraca 0
    {
        int sv[2];
        socketpair(AF_UNIX, SOCK_STREAM, 0, sv);
        set_nonblock(sv[0]);
        ctl(ep, EPOLL_CTL_ADD, sv[0], EPOLLIN | EPOLLRDHUP);
        close(sv[1]);
        int n = wait_ms(ep, evs, 8, 200);
        uint32_t e = n == 1 ? evs[0].events : 0;
        ssize_t r = read(sv[0], buf, sizeof buf);
        char d[160];
        std::snprintf(d, sizeof d, "n=%d IN=%d RDHUP=%d HUP=%d, read=%zd (expected IN|RDHUP, read=0)", n, !!(e & EPOLLIN), !!(e & EPOLLRDHUP), !!(e & EPOLLHUP), r);
        report("F zamkniecie peera", n == 1 && (e & EPOLLIN) && (e & EPOLLRDHUP) && r == 0, d);
        ctl(ep, EPOLL_CTL_DEL, sv[0], 0); close(sv[0]);
    }

    // G. EPOLL_CTL_MOD: IN -> OUT
    {
        int sv[2];
        socketpair(AF_UNIX, SOCK_STREAM, 0, sv);
        set_nonblock(sv[0]);
        ctl(ep, EPOLL_CTL_ADD, sv[0], EPOLLIN);
        int n1 = wait_ms(ep, evs, 8, 30);
        ctl(ep, EPOLL_CTL_MOD, sv[0], EPOLLOUT);
        int n2 = wait_ms(ep, evs, 8, 100);
        std::snprintf(buf, sizeof buf, "IN(pusty)=%d, po MOD na OUT=%d (expected 0,1)", n1, n2);
        report("G EPOLL_CTL_MOD", n1 == 0 && n2 == 1 && (evs[0].events & EPOLLOUT), buf);
        ctl(ep, EPOLL_CTL_DEL, sv[0], 0); close(sv[0]); close(sv[1]);
    }

    // H. DEL: brak zdarzeń po wyrejestrowaniu
    {
        int p[2]; make_pipe(p);
        ctl(ep, EPOLL_CTL_ADD, p[0], EPOLLIN);
        ctl(ep, EPOLL_CTL_DEL, p[0], 0);
        (void)!write(p[1], "x", 1);
        int n = wait_ms(ep, evs, 8, 50);
        std::snprintf(buf, sizeof buf, "n=%d (expected 0)", n);
        report("H EPOLL_CTL_DEL", n == 0, buf);
        close(p[0]); close(p[1]);
    }

    // I. TCP loopback: listen fd gotowy po connect, accept działa
    {
        int ls = socket(AF_INET, SOCK_STREAM, 0);
        int one = 1; setsockopt(ls, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
        sockaddr_in a{}; a.sin_family = AF_INET; a.sin_addr.s_addr = htonl(INADDR_LOOPBACK); a.sin_port = 0;
        bind(ls, (sockaddr*)&a, sizeof a); listen(ls, 16); set_nonblock(ls);
        socklen_t al = sizeof a; getsockname(ls, (sockaddr*)&a, &al);
        ctl(ep, EPOLL_CTL_ADD, ls, EPOLLIN);
        int n0 = wait_ms(ep, evs, 8, 30);
        int cs = socket(AF_INET, SOCK_STREAM, 0);
        connect(cs, (sockaddr*)&a, sizeof a);
        int n1 = wait_ms(ep, evs, 8, 500);
        int as = accept(ls, nullptr, nullptr);
        std::snprintf(buf, sizeof buf, "przed connect=%d, po=%d, accept fd=%d (expected 0,1,>=0)", n0, n1, as);
        report("I TCP listen/accept przez epoll", n0 == 0 && n1 == 1 && as >= 0, buf);
        ctl(ep, EPOLL_CTL_DEL, ls, 0); if (as >= 0) close(as); close(cs); close(ls);
    }

    // J. narzut: pipe wake + epoll_wait + read, jednowątkowo
    {
        int p[2]; make_pipe(p);
        ctl(ep, EPOLL_CTL_ADD, p[0], EPOLLIN);
        constexpr int N = 200000;
        auto t0 = std::chrono::steady_clock::now();
        for (int i = 0; i < N; ++i) {
            (void)!write(p[1], "x", 1);
            wait_ms(ep, evs, 8, 0);
            (void)!read(p[0], buf, 1);
        }
        double ns = (double)std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count() / N;
        std::snprintf(buf, sizeof buf, "%.0f ns / cykl (write + epoll_wait + read), N=%d", ns, N);
        report("J narzut cyklu wake (informacyjnie)", true, buf);
        ctl(ep, EPOLL_CTL_DEL, p[0], 0); close(p[0]); close(p[1]);
    }

#ifdef HAVE_EVENTFD_H
    {
        int efd = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
        std::snprintf(buf, sizeof buf, "eventfd() zwrocil %d%s", efd, efd < 0 ? " (errno: " : "");
        if (efd < 0) { std::strncat(buf, std::strerror(errno), 40); std::strncat(buf, ")", 2); }
        report("K eventfd dostepny (informacyjnie)", true, buf);
        if (efd >= 0) close(efd);
    }
#else
    report("K eventfd dostepny (informacyjnie)", true, "brak <sys/eventfd.h>");
#endif

    close(ep);
    std::printf("\nRozbieznosci wzgledem semantyki Linuksa: %d\n", g_fail);
    return 0;
}
