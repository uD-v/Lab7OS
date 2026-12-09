// client — консольний клієнт IdeaBoard для перевірок (T1, T2, T4, T5).
//   ./client --port 50707 --id A
// Команди зі stdin (по одній у рядку; '#' — коментар):
//   start <ideas_ms> <vote_ms>   add <idea_id> <текст...>   vote <idea_id>
//   list   results   probe <token>   quit   raw <рядок як є>   help
//   wait <EVT-тип> [перше поле] [секунди]  — чекати подію (напр. wait PHASE VOTING 60)
// RES і EVT друкуються з часом; EVT — одразу, навіть поки чекаємо відповідь.

#include "client_core.h"
#include "io.h"
#include "journal.h"
#include "protocol.h"

#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <ctime>
#include <iostream>
#include <mutex>
#include <sstream>
#include <string>
#include <unistd.h>   // isatty, getpid
#include <vector>

using namespace ib;

namespace {

std::mutex g_out_mtx;   // stdout пишуть два потоки: main і потік-читач

std::string now_hms() {
    using namespace std::chrono;
    auto now = system_clock::now();
    int ms = static_cast<int>(duration_cast<milliseconds>(now.time_since_epoch()).count() % 1000);
    std::time_t t = system_clock::to_time_t(now);
    std::tm tm{};
    ::localtime_r(&t, &tm);
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%02d:%02d:%02d.%03d", tm.tm_hour, tm.tm_min, tm.tm_sec, ms);
    return buf;
}

void print(const std::string& s) {
    std::lock_guard<std::mutex> lk(g_out_mtx);
    std::cout << '[' << now_hms() << "] " << s << std::endl;
}

std::string show(const Response& r) {
    std::string s = "RES #" + std::to_string(r.id) + (r.ok ? " OK" : " ERR ");
    if (!r.ok) return s + to_string(r.code);
    if (!r.data.empty()) s += " " + join(r.data, ';');
    return s;
}

// Отримані події — для команди wait (синхронізація за подією, а не за sleep).
std::mutex g_evt_mtx;
std::condition_variable g_evt_cv;
std::vector<Event> g_events;
bool g_disconnected = false;

bool wait_event(const std::string& type, const std::string& first, int seconds) {
    std::unique_lock<std::mutex> lk(g_evt_mtx);
    auto match = [&] {
        if (g_disconnected) return true;
        for (const auto& e : g_events)
            if (e.type == type && (first.empty() || (!e.data.empty() && e.data[0] == first)))
                return true;
        return false;
    };
    bool ok = g_evt_cv.wait_for(lk, std::chrono::seconds(seconds), match);
    return ok && !g_disconnected;
}

void usage() {
    std::cout << "commands: start <ideas_ms> <vote_ms> | add <id> <text> | vote <id> | list |\n"
                 "          results | probe <token> | raw <line> | wait <TYPE> [arg] [sec] |\n"
                 "          quit | help\n";
}

}  // namespace

int main(int argc, char* argv[]) {
    std::uint16_t port = kDefaultPort;
    std::string id;
    for (int i = 1; i + 1 < argc; i += 2) {
        std::string k = argv[i];
        if (k == "--port") {
            if (!parse_port(argv[i + 1], port)) {
                std::cerr << "bad port\n";
                return 2;
            }
        } else if (k == "--id") {
            id = argv[i + 1];
        }
    }
    if (id.empty()) {
        std::cerr << "usage: client --port 50707 --id A\n";
        return 2;
    }

    Journal journal;
    if (!journal.open("client")) std::cerr << "warning: cannot open journal in logs/\n";

    ClientCore core;
    core.set_journal(&journal);
    // Колбеки виконуються в потоці-читачі — тут лише друк і запис у спільний список.
    core.on_response = [](const Response& r) { print("<- " + show(r)); };
    core.on_event = [](const Event& e) {
        print("<- EVT " + e.type + (e.data.empty() ? "" : " " + join(e.data, ';')));
        {
            std::lock_guard<std::mutex> lk(g_evt_mtx);
            g_events.push_back(e);
        }
        g_evt_cv.notify_all();
    };
    core.on_disconnected = [](const std::string& reason) {
        print("disconnected: " + reason);
        {
            std::lock_guard<std::mutex> lk(g_evt_mtx);
            g_disconnected = true;
        }
        g_evt_cv.notify_all();
    };

    ClientCore::HelloInfo hello;
    std::string err;
    if (!core.connect(port, id, hello, err)) {
        print("connect failed: " + err);
        return 1;
    }
    print("connected as " + id + ", my pid " + std::to_string(::getpid()) + ", server pid " +
          std::to_string(hello.server_pid) + ", phase " + hello.phase + ", remaining " +
          std::to_string(hello.remaining_ms) + " ms");

    {
        // Фаза з HELLO — як уже отримана подія: "wait PHASE IDEAS" не чекатиме
        // події, яка була до нашого підключення.
        std::lock_guard<std::mutex> lk(g_evt_mtx);
        g_events.push_back({"PHASE", {hello.phase, std::to_string(hello.remaining_ms)}});
    }

    const bool echo = !::isatty(STDIN_FILENO);   // при запуску зі скрипта показуємо команди
    std::string line;
    while (std::getline(std::cin, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty() || line[0] == '#') continue;
        if (echo) print("> " + line);

        std::istringstream in(line);
        std::string cmd;
        in >> cmd;
        std::string op;
        std::vector<std::string> args;

        if (cmd == "help") { usage(); continue; }
        if (cmd == "quit") break;
        if (cmd == "raw") {
            std::string rest;
            std::getline(in >> std::ws, rest);
            if (!core.send_raw(rest, err)) print("error: " + err);
            continue;
        }
        if (cmd == "wait") {
            std::string type, first;
            int sec = 120;
            in >> type >> first >> sec;
            // "wait RESULT_READY 20": число на місці поля — це секунди
            if (!first.empty() && first.find_first_not_of("0123456789") == std::string::npos) {
                sec = std::stoi(first);
                first.clear();
            }
            if (!wait_event(type, first, sec)) print("wait: no EVT " + type + " " + first);
            continue;
        }

        std::string a, b;
        if (cmd == "start") { op = "START"; in >> a >> b; args = {a, b}; }
        else if (cmd == "add") {
            op = "ADD";
            in >> a;
            std::getline(in >> std::ws, b);   // текст ідеї — до кінця рядка, з пробілами
            args = {a, b};
        }
        else if (cmd == "vote")    { op = "VOTE"; in >> a; args = {a}; }
        else if (cmd == "list")    { op = "LIST"; }
        else if (cmd == "results") { op = "RESULTS"; }
        else if (cmd == "probe")   { op = "PROBE"; in >> a; args = {a}; }
        else { print("unknown command, type help"); continue; }

        Response r;
        if (!core.call(op, args, r, err)) {
            print("error: " + err);
            if (!core.is_connected()) break;
            continue;
        }
        print("<- " + show(r));
    }

    core.quit();   // QUIT → OK → закриття з'єднання → join потоку-читача
    return 0;
}
