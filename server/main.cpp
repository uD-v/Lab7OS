// BoardServer — точка входу.
//   server [--port 50707] [--helper /шлях/до/tally]
#include <climits>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <string>
#include <thread>
#include <unistd.h>

#include "board.h"
#include "helper_link.h"
#include "journal.h"
#include "server.h"

namespace {

volatile std::sig_atomic_t g_stop = 0;

// В обробнику сигналу можна робити лише async-signal-safe дії,
// тому тільки встановлюємо прапорець; завершення — у звичайному коді.
void on_signal(int) { g_stop = 1; }

// За замовчуванням tally лежить поруч із виконуваним файлом сервера.
std::string default_helper_path() {
    char buf[PATH_MAX];
    ssize_t n = readlink("/proc/self/exe", buf, sizeof buf - 1);
    if (n <= 0) return "./tally";
    buf[n] = '\0';
    std::string exe(buf);
    return exe.substr(0, exe.rfind('/')) + "/tally";
}

}  // namespace

int main(int argc, char** argv) {
    int port = 50707;
    std::string helper_path = default_helper_path();
    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        if (a == "--port" && i + 1 < argc) {
            port = std::atoi(argv[++i]);
        } else if (a == "--helper" && i + 1 < argc) {
            helper_path = argv[++i];
        } else {
            std::fprintf(stderr, "usage: %s [--port N] [--helper PATH]\n", argv[0]);
            return 2;
        }
    }
    if (port <= 0 || port > 65535) {
        std::fprintf(stderr, "bad port\n");
        return 2;
    }

    // Запис у закритий сокет/pipe не повинен вбивати сервер сигналом SIGPIPE:
    // натомість send()/write() повернуть -1 з errno = EPIPE.
    std::signal(SIGPIPE, SIG_IGN);

    // Без SA_RESTART: poll() перерветься з EINTR і цикл accept перевірить g_stop.
    struct sigaction sa{};
    sa.sa_handler = on_signal;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGINT, &sa, nullptr);
    sigaction(SIGTERM, &sa, nullptr);

    Journal journal;
    journal.set_echo(true);  // кожен рядок журналу — також у консоль сервера
    if (!journal.open("server")) {
        std::perror("journal");
        return 1;
    }

    HelperLink helper;
    // Повідомлення HelperLink (PID помічника, тайм-аути, код завершення) — у журнал сервера.
    helper.set_logger([&journal](const std::string& op, const std::string& result) {
        journal.log("-", "HELPER", op, result);
    });
    if (!helper.start(helper_path)) {
        journal.log("-", "-", "HELPER_START", "failed: " + helper_path);
        return 1;
    }
    journal.log("-", "-", "START", "server pid=" + std::to_string(getpid()) +
                                       " helper pid=" + std::to_string(helper.pid()));

    Board board;
    Server server(port, board, helper, journal);
    if (!server.listen_local()) return 1;

    // Потік таймера фаз: сам переводить фази й розсилає події.
    std::thread timer([&] {
        board.run_timer(helper, [&](const std::vector<Event>& ev) { server.broadcast(ev); }, journal);
    });

    server.run(g_stop);  // до Ctrl+C / SIGTERM

    board.stop();
    timer.join();
    helper.stop();
    journal.log("-", "-", "EXIT", "clean shutdown");
    return 0;
}
