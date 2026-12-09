// Інтерфейс зв'язку сервера з TallyService.
// Власник реалізації — Бекенд-2 (server/helper_link.cpp: pipe, fork, exec,
// потік-читач). Бекенд-1 лише викликає ці методи.
//
// Домовленості:
//  * усі методи потокобезпечні (їх викликають різні потоки сервера);
//  * кожен метод блокується не довше ~10 с (тайм-аут відповіді помічника);
//  * сервер НЕ тримає mutex стану дошки під час цих викликів.
#pragma once

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <sys/types.h>
#include <vector>

struct Ballot {
    std::string client_id;
    std::vector<std::string> idea_ids;
};

class HelperLink {
public:
    HelperLink();
    ~HelperLink();
    HelperLink(const HelperLink&) = delete;
    HelperLink& operator=(const HelperLink&) = delete;

    // Запустити TallyService (path — шлях до виконуваного файлу) і створити pipe.
    // Після fork+exec робить PROBE: true лише якщо помічник справді відповів.
    bool start(const std::string& path);

    // PROBE;<token> -> ACK;<token>. true лише якщо отримано ACK із тим самим token.
    bool probe(const std::string& token);

    // IDEA;<id>;<author> -> ACK;<id>.
    bool add_idea(const std::string& idea_id, const std::string& author);

    // BALLOT... + TALLY -> RANK;<рейтинг>;<total>.
    // Повертає вміст після "RANK;", напр. "I3=3,I4=2,I1=1,I2=1;7",
    // або nullopt при помилці / тайм-ауті / завершенні помічника.
    std::optional<std::string> tally(const std::vector<Ballot>& ballots);

    bool alive() const;
    pid_t pid() const;

    // END, закрити pipe, дочекатися процесу (waitpid).
    void stop();

    // ---- необов'язкові додатки (не змінюють контракт вище) ----

    // Журнал: колбек викликається з різних потоків, тож має бути потокобезпечним.
    // Викликати до start(). Якщо не задати — журнал помічника-зв'язку не пишеться.
    using LogFn = std::function<void(const std::string& op, const std::string& result)>;
    void set_logger(LogFn log);

    // Шлях до виконуваного файлу <name> у тому ж каталозі, що й поточна програма,
    // напр. HelperLink::sibling_path("tally").
    static std::string sibling_path(const std::string& name);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};