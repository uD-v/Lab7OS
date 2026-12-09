// ТИМЧАСОВА мінімальна версія, щоб сервер збирався.
// Власник модуля — Фронт-1; він може замінити реалізацію, зберігши інтерфейс.
#pragma once

#include <chrono>
#include <cstdio>
#include <ctime>
#include <mutex>
#include <string>
#include <sys/stat.h>
#include <unistd.h>

// Журнал операцій: logs/journal_<role>_<pid>.csv
// Поля: time_iso,pid,role,client_id,req_id_or_evt,op,result
// Потокобезпечний: різні потоки сервера пишуть у нього одночасно.
class Journal {
public:
    ~Journal() {
        if (f_) std::fclose(f_);
    }

    bool open(const std::string& role) {
        role_ = role;
        pid_ = getpid();
        mkdir("logs", 0755);  // EEXIST — не помилка
        std::string path = "logs/journal_" + role + "_" + std::to_string(pid_) + ".csv";
        f_ = std::fopen(path.c_str(), "w");
        if (!f_) return false;
        std::fprintf(f_, "time_iso,pid,role,client_id,req_id_or_evt,op,result\n");
        std::fflush(f_);
        return true;
    }

    void log(const std::string& client_id, const std::string& req_or_evt,
             const std::string& op, const std::string& result) {
        std::string line = now_iso() + "," + std::to_string(pid_) + "," + role_ + "," +
                           csv(client_id) + "," + csv(req_or_evt) + "," + csv(op) + "," +
                           csv(result);
        std::lock_guard<std::mutex> lk(mu_);
        if (f_) {
            std::fprintf(f_, "%s\n", line.c_str());
            std::fflush(f_);
        }
        std::fprintf(stderr, "[%s] %s\n", role_.c_str(), line.c_str());  // дубль у консоль
    }

    // Те саме, що log(), але без дубля в stderr: клієнт сам друкує RES/EVT
    // у консоль, і повтор кожного рядка заважав би інтерактивній роботі.
    void write(const std::string& client_id, const std::string& req_or_evt,
               const std::string& op, const std::string& result) {
        std::string line = now_iso() + "," + std::to_string(pid_) + "," + role_ + "," +
                           csv(client_id) + "," + csv(req_or_evt) + "," + csv(op) + "," +
                           csv(result);
        std::lock_guard<std::mutex> lk(mu_);
        if (f_) {
            std::fprintf(f_, "%s\n", line.c_str());
            std::fflush(f_);
        }
    }

private:
    static std::string csv(const std::string& s) {
        if (s.find_first_of(",\"") == std::string::npos) return s;
        std::string out = "\"";
        for (char c : s) {
            if (c == '"') out += '"';
            out += c;
        }
        return out + "\"";
    }

    static std::string now_iso() {
        using namespace std::chrono;
        auto now = system_clock::now();  // для журналу потрібен календарний час
        std::time_t t = system_clock::to_time_t(now);
        long ms = static_cast<long>(duration_cast<milliseconds>(now.time_since_epoch()).count() % 1000);
        std::tm tm{};
        localtime_r(&t, &tm);
        char buf[32];
        std::strftime(buf, sizeof buf, "%Y-%m-%dT%H:%M:%S", &tm);
        char out[40];
        std::snprintf(out, sizeof out, "%s.%03ld", buf, ms);
        return out;
    }

    std::mutex mu_;
    std::FILE* f_ = nullptr;
    std::string role_;
    pid_t pid_ = 0;
};

// Клієнтський код звертається до журналу як ib::Journal.
namespace ib {
using ::Journal;
}
