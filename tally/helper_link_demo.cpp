// tally/helper_link_demo.cpp — швидка самоперевірка HelperLink без сервера (Бекенд-2).
//
//   ./helper_demo <шлях до tally>          T1 + T2: PROBE від A,B,C і контрольний сценарій
//   ./helper_demo <шлях до tally> --kill   T6: вбити помічника і перевірити швидкий HELPER_ERROR
//
// Код завершення 0 — усе добре, 1 — перевірка не пройшла.
#include <chrono>
#include <cstdio>
#include <string>
#include <thread>
#include <vector>

#include <signal.h>

#include "helper_link.h"

static int g_fail = 0;

static void check(bool ok, const char* what) {
    std::printf("[%s] %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok) ++g_fail;
}

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr, "usage: %s <path-to-tally> [--kill]\n", argv[0]);
        return 2;
    }
    const bool kill_mode = (argc >= 3 && std::string(argv[2]) == "--kill");

    HelperLink link([](const std::string& op, const std::string& res) {
        std::fprintf(stderr, "  [link] %-6s %s\n", op.c_str(), res.c_str());
    });

    check(link.start(argv[1]), "start() запустив помічника");
    std::printf("PID помічника: %d\n", static_cast<int>(link.pid()));

    // T1: три «клієнти» одночасно шлють PROBE зі своїми токенами
    bool ok[3] = {false, false, false};
    std::vector<std::thread> threads;
    const char* tokens[3] = {"tokA", "tokB", "tokC"};
    for (int i = 0; i < 3; ++i) {
        threads.emplace_back([&, i] { ok[i] = link.probe(tokens[i]); });
    }
    for (auto& t : threads) t.join();
    check(ok[0] && ok[1] && ok[2], "T1: PROBE від A, B, C — токени збіглися");

    // T2: контрольний сценарій варіанта
    check(link.add_idea("I1", "A"), "ADD I1 (A)");
    check(link.add_idea("I2", "B"), "ADD I2 (B)");
    check(link.add_idea("I3", "B"), "ADD I3 (B)");
    check(link.add_idea("I4", "C"), "ADD I4 (C)");
    std::vector<Ballot> ballots = {
        {"A", {"I1", "I3"}},
        {"B", {"I2", "I3", "I4"}},
        {"C", {"I3", "I4"}},
    };
    TallyResult res;
    check(link.tally(ballots, res), "tally() відповів");
    std::printf("ranking=%s total=%d top3=%s\n", res.ranking.c_str(), res.total_votes, res.top3.c_str());
    check(res.ranking == "I3=3,I4=2,I1=1,I2=1", "T2: рейтинг I3=3,I4=2,I1=1,I2=1");
    check(res.total_votes == 7, "T2: 7 голосів");
    check(res.top3 == "I3,I4,I1", "T2: топ-3 I3,I4,I1");

    if (kill_mode) {
        // T6: вбиваємо помічника посеред роботи
        std::printf("kill -9 %d ...\n", static_cast<int>(link.pid()));
        kill(link.pid(), SIGKILL);
        auto t0 = std::chrono::steady_clock::now();
        bool r = link.probe("after_kill");
        auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                      std::chrono::steady_clock::now() - t0).count();
        std::printf("PROBE після kill: %s за %lld мс\n", r ? "OK" : "ERR;HELPER_ERROR", (long long)ms);
        check(!r, "T6: PROBE після kill повернув помилку");
        check(ms < 1000, "T6: без зависання (< 1 с)");
        check(!link.alive(), "T6: alive() == false");
    }

    link.stop();
    std::printf(g_fail == 0 ? "ALL OK\n" : "FAILED: %d\n", g_fail);
    return g_fail == 0 ? 0 : 1;
}
