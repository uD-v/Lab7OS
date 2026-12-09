// Стан дошки IdeaBoard: фази, ідеї, голоси, рейтинг.
// Модуль НЕ працює з сокетами: отримує команду, повертає відповідь
// і список подій, які мережевий шар (server.cpp) розішле клієнтам.
// Тому його логіку можна перевірити без мережі.
#pragma once

#include <chrono>
#include <condition_variable>
#include <functional>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <vector>

#include "helper_link.h"
#include "journal.h"

// Подія для розсилки: готовий рядок "EVT;..." (без '\n').
// skip_client — кому НЕ надсилати ("" — надіслати всім).
struct Event {
    std::string line;
    std::string skip_client;
};

// Результат обробки команди.
// ok=true  -> data — поля після "OK" (може бути порожнім);
// ok=false -> data — код помилки (BAD_STATE, DUPLICATE, ...).
struct Outcome {
    bool ok = true;
    std::string data;
    std::vector<Event> events;
};

enum class Phase { Idle, Ideas, Voting, Closed };

class Board {
public:
    using Clock = std::chrono::steady_clock;  // монотонний годинник для дедлайнів

    Outcome hello_info();  // "<phase>;<remaining_ms>"
    Outcome start(const std::string& client, const std::vector<std::string>& args);
    Outcome vote(const std::string& client, const std::vector<std::string>& args);
    Outcome list();
    Outcome results();

    // ADD виконується у два кроки, бо між ними сервер чекає ACK від TallyService,
    // а тримати mutex стану під час обміну з іншим процесом не можна.
    //  1) add_begin  — перевірити й зарезервувати ID (ідея ще невидима);
    //  2) add_commit — зробити ідею видимою (після ACK) або add_rollback — скасувати.
    Outcome add_begin(const std::string& client, const std::vector<std::string>& args,
                      std::string& idea_id_out);
    Outcome add_commit(const std::string& idea_id);
    void add_rollback(const std::string& idea_id);

    // Цикл потоку таймера фаз. Чекає дедлайну, переводить фази,
    // після CLOSED передає бюлетені в TallyService і зберігає рейтинг.
    // publish — функція розсилки подій (її дає мережевий шар).
    void run_timer(HelperLink& helper, const std::function<void(const std::vector<Event>&)>& publish,
                   Journal& journal);
    void stop();

private:
    struct Idea {
        std::string author;
        std::string text;
        bool visible = false;  // false — зарезервована, чекає ACK помічника
    };

    // Усі методи *_locked викликаються лише під mu_.
    void advance_locked(Clock::time_point now, std::vector<Event>& events);
    long long remaining_ms_locked(Clock::time_point now) const;
    std::vector<Ballot> ballots_locked() const;

    std::mutex mu_;               // захищає все нижче
    std::condition_variable cv_;  // будить потік таймера

    Phase phase_ = Phase::Idle;
    Clock::time_point deadline_{};
    std::chrono::milliseconds vote_dur_{0};

    std::map<std::string, Idea> ideas_;
    std::vector<std::string> order_;  // порядок додавання — для LIST
    std::map<std::string, std::set<std::string>> votes_;  // client_id -> ідеї

    bool tally_started_ = false;
    bool results_ready_ = false;
    bool results_failed_ = false;
    std::string results_;  // "I3=3,I4=2,I1=1,I2=1;I3,I4,I1"

    bool stop_ = false;
};
