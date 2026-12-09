#pragma once
// ClientCore — мережеве ядро клієнта IdeaBoard (без Qt).
// Використовують: client_cli, GUI (Фронт-2), loadtest (Тестування).
//
// ┌──────────────────────────────────────────────────────────────────────┐
// │ УВАГА, ФРОНТ-2: колбеки on_response / on_event / on_disconnected     │
// │ викликаються з ПОТОКУ-ЧИТАЧА, а НЕ з UI-потоку Qt!                   │
// │ Не чіпайте віджети з колбека. Передайте дані в UI-потік, напр.:       │
// │   QMetaObject::invokeMethod(window, [=]{ ... }, Qt::QueuedConnection);│
// │ Також у колбеку НЕ можна викликати call() — це взаємоблокування      │
// │ (call() чекає відповіді, яку мав би прочитати цей самий потік).       │
// └──────────────────────────────────────────────────────────────────────┘
//
// Модель: одне постійне TCP-з'єднання; один потік-читач; не більше
// одного незавершеного REQ (правило протоколу). Тайм-аут запиту — 10 с.

#include "journal.h"
#include "protocol.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace ib {

class ClientCore {
public:
    using Clock = std::chrono::steady_clock;
    static constexpr std::chrono::milliseconds kRequestTimeout{10000};

    struct HelloInfo {
        long server_pid = 0;
        std::string phase;        // IDLE, IDEAS, VOTING, CLOSED
        long remaining_ms = 0;    // залишок поточної фази; відлік клієнт веде сам
    };

    // ---- Колбеки (встановити ДО connect; викликаються з потоку-читача) ----
    // Відповідь на запит, надісланий через request(); також «чужі» RES:
    // на send_raw(), запізнілі після тайм-ауту, RES з id 0.
    // Якщо відповіді немає 10 с — приходить Response{ok=false, code=TIMEOUT}.
    std::function<void(const Response&)> on_response;
    std::function<void(const Event&)> on_event;
    // Викликається рівно один раз, коли з'єднання закрилося (будь-якою стороною).
    std::function<void(const std::string& reason)> on_disconnected;

    ClientCore() = default;
    ~ClientCore();                         // закриває з'єднання БЕЗ QUIT
    ClientCore(const ClientCore&) = delete;
    ClientCore& operator=(const ClientCore&) = delete;

    void set_journal(Journal* j) { journal_ = j; }

    // socket + connect на 127.0.0.1:port, запуск потоку-читача, HELLO.
    // false — помилка (текст в err; напр. "HELLO rejected: DUPLICATE").
    bool connect(std::uint16_t port, const std::string& client_id,
                 HelloInfo& info, std::string& err);

    // Асинхронний запит: повертає request_id (>0), відповідь прийде в on_response.
    // 0 — відмова (err): немає з'єднання, попередній запит ще без відповіді,
    // або поле містить ';' / CR / LF, або кадр > 512 байтів.
    long long request(const std::string& op, const std::vector<std::string>& args,
                      std::string& err);

    // Синхронний запит: надіслати й чекати відповідь (або TIMEOUT/DISCONNECTED).
    // true — відповідь є в out (out.ok може бути false — це ERR сервера);
    // false — запит не вдалося надіслати (err). Зручно для CLI і для RTT у loadtest.
    // НЕ викликати з колбека.
    bool call(const std::string& op, const std::vector<std::string>& args,
              Response& out, std::string& err);

    // Надіслати довільний рядок як є (для T4: «сира команда»). '\n' додається,
    // якщо його нема. Правило «один незавершений REQ» тут НЕ перевіряється;
    // відповідь прийде в on_response.
    bool send_raw(const std::string& line, std::string& err);

    // QUIT → дочекатися OK або тайм-ауту → shutdown + close → join потоку.
    // Безпечно викликати кілька разів.
    void quit();

    // Закрити з'єднання БЕЗ QUIT (shutdown + join + close). Сервер побачить EOF —
    // як при T5. Безпечно викликати кілька разів; використовує деструктор і QtClient.
    void close();

    bool is_connected() const { return connected_; }
    const std::string& client_id() const { return client_id_; }

private:
    long long send_request(const std::string& op, const std::vector<std::string>& args,
                           bool sync, std::string& err);
    void reader_loop();
    void handle_line(const std::string& line);
    void finish_pending(const Response& r);
    void fail_pending_if(bool only_if_expired, ErrorCode code);
    void log(const std::string& id, const std::string& op, const std::string& result);

    int fd_ = -1;
    std::string client_id_;
    std::thread reader_;
    std::atomic<bool> connected_{false};
    std::atomic<bool> stopping_{false};   // закриття ініціював клієнт

    std::mutex write_mtx_;   // лише один потік пише в сокет одночасно

    std::mutex state_mtx_;   // захищає поля нижче; під ним НІЯКОГО I/O
    std::condition_variable cv_;
    long long next_id_ = 1;
    long long pending_id_ = 0;    // 0 — немає незавершеного запиту
    bool pending_sync_ = false;   // чекає call(), а не on_response
    std::string pending_op_;
    Clock::time_point pending_deadline_;
    bool sync_done_ = false;
    Response sync_result_;

    Journal* journal_ = nullptr;
};

}  // namespace ib
