// server/helper_link.h — зв'язок сервера з TallyService через два анонімні pipe (Бекенд-2)
//
//   сервер --[command pipe]--> stdin  помічника
//   сервер <--[reply pipe]---- stdout помічника
//
// Усі публічні методи потокобезпечні й НЕ вимагають, щоб викликач тримав mutex стану.
// Будь-яка помилка (помічник мертвий, тайм-аут, неправильна відповідь) -> повертається false;
// сервер у цьому разі відповідає клієнту ERR;HELPER_ERROR.
#pragma once

#include <atomic>
#include <condition_variable>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <sys/types.h>

// Бюлетень одного клієнта: за які ідеї він проголосував.
struct Ballot {
    std::string client_id;
    std::vector<std::string> idea_ids;
};

// Відповідь на TALLY.
struct TallyResult {
    std::string ranking;    // "I3=3,I4=2,I1=1,I2=1" (як прийшло від помічника)
    int total_votes = 0;    // 7
    std::string top3;       // "I3,I4,I1"
};

class HelperLink {
public:
    // Колбек журналу: викликається з різних потоків, тож має бути потокобезпечним
    // (Journal від Фронт-1 має це забезпечувати). Може бути порожнім.
    using LogFn = std::function<void(const std::string& op, const std::string& result)>;

    explicit HelperLink(LogFn log = nullptr);
    ~HelperLink();  // викликає stop()

    HelperLink(const HelperLink&) = delete;
    HelperLink& operator=(const HelperLink&) = delete;

    // fork + exec помічника і перевірка зв'язку (PROBE). false — помічник не запустився.
    bool start(const std::string& helper_path);

    bool probe(const std::string& token);
    bool add_idea(const std::string& idea_id, const std::string& author);
    // Надсилає всі бюлетені й TALLY. Бюлетень клієнта замінює його попередній.
    bool tally(const std::vector<Ballot>& ballots, TallyResult& result);

    bool alive() const;      // помічник живий і зв'язок у порядку
    pid_t pid() const { return pid_; }  // для T1 («показати PID помічника»)

    // END -> закрити pipe -> дочекатися читача -> waitpid. Безпечно викликати повторно.
    void stop();

    // Шлях до виконуваного файлу <name> у тому ж каталозі, що й поточна програма.
    static std::string sibling_path(const std::string& name);

private:
    bool exchange_locked(const std::string& request, std::string& reply);
    bool probe_locked(const std::string& token);
    bool send_line(const std::string& line);
    bool wait_reply(std::string& out);
    void clear_slot();
    void mark_dead();
    void reader_loop();
    void stop_locked();
    void log(const std::string& op, const std::string& result) const;

    LogFn log_;

    std::mutex io_mtx_;       // серіалізує весь обмін «запит -> відповідь» (і start/stop)
    bool started_ = false;    // під io_mtx_
    pid_t pid_ = -1;
    int cmd_fd_ = -1;         // кінець запису: сервер -> помічник
    int reply_fd_ = -1;       // кінець читання: помічник -> сервер
    std::thread reader_;

    std::mutex m_;                  // захищає slot_/has_slot_ і разом з cv_ — alive_
    std::condition_variable cv_;
    std::string slot_;              // остання відповідь, яку прочитав потік-читач
    bool has_slot_ = false;
    std::atomic<bool> alive_{false};   // змінюється лише під m_
    std::atomic<bool> broken_{false};  // тайм-аут: потік відповідей розсинхронізовано
};
