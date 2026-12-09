#include "client_core.h"

#include "io.h"
#include "line_buffer.h"

#include <cerrno>
#include <cstdio>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

namespace ib {

ClientCore::~ClientCore() { close(); }

void ClientCore::log(const std::string& id, const std::string& op, const std::string& result) {
    if (journal_) journal_->write(client_id_, id, op, result);
}

// ---------------------------------------------------------------- connect
bool ClientCore::connect(std::uint16_t port, const std::string& client_id,
                         HelloInfo& info, std::string& err) {
    if (fd_ != -1) {
        err = "already connected";
        return false;
    }
    fd_ = connect_local(port, err);   // socket() + connect(), див. common/io.cpp
    if (fd_ < 0) return false;

    client_id_ = client_id;
    stopping_ = false;
    {
        std::lock_guard<std::mutex> lk(state_mtx_);
        connected_ = true;
        next_id_ = 1;
        pending_id_ = 0;
    }
    // Потік-читач стартує ДО HELLO: саме він прочитає відповідь на HELLO.
    reader_ = std::thread(&ClientCore::reader_loop, this);

    Response r;
    if (!call("HELLO", {}, r, err)) {
        close();
        return false;
    }
    if (!r.ok) {
        err = std::string("HELLO rejected: ") + to_string(r.code);
        close();
        return false;
    }
    // OK;<server_pid>;<phase>;<remaining_ms>
    long long pid = 0;
    if (r.data.size() < 3 || !parse_positive_int(r.data[0], pid)) {
        err = "bad HELLO answer";
        close();
        return false;
    }
    info.server_pid = static_cast<long>(pid);
    info.phase = r.data[1];
    info.remaining_ms = std::atol(r.data[2].c_str());
    return true;
}

// ---------------------------------------------------------------- запити
long long ClientCore::send_request(const std::string& op, const std::vector<std::string>& args,
                                   bool sync, std::string& err) {
    long long id;
    std::string line;
    {
        std::lock_guard<std::mutex> lk(state_mtx_);
        if (!connected_) {
            err = "not connected";
            return 0;
        }
        if (pending_id_ != 0) {
            err = "request #" + std::to_string(pending_id_) + " is still waiting for answer";
            return 0;
        }
        line = format_request({next_id_, client_id_, op, args});
        if (line.empty()) {
            err = "invalid field (';', CR, LF) or request longer than 512 bytes";
            return 0;
        }
        id = next_id_++;
        // Реєструємо очікування ДО send: відповідь може прийти дуже швидко.
        pending_id_ = id;
        pending_sync_ = sync;
        pending_op_ = op;
        pending_deadline_ = Clock::now() + kRequestTimeout;
        sync_done_ = false;
    }

    bool ok;
    int saved_errno = 0;
    {
        std::lock_guard<std::mutex> lk(write_mtx_);   // окремий mutex запису
        ok = send_all(fd_, line);
        if (!ok) saved_errno = errno;                 // зберігаємо errno одразу
    }
    if (!ok) {
        std::lock_guard<std::mutex> lk(state_mtx_);
        if (pending_id_ == id) pending_id_ = 0;
        err = "send: " + errno_text(saved_errno);
        return 0;
    }
    log(std::to_string(id), op, "SENT");
    return id;
}

long long ClientCore::request(const std::string& op, const std::vector<std::string>& args,
                              std::string& err) {
    return send_request(op, args, false, err);
}

bool ClientCore::call(const std::string& op, const std::vector<std::string>& args,
                      Response& out, std::string& err) {
    if (std::this_thread::get_id() == reader_.get_id()) {
        err = "call() from callback would deadlock; use request()";
        return false;
    }
    if (send_request(op, args, true, err) == 0) return false;

    // Чекаємо без sleep: потік-читач гарантовано завершить очікування —
    // відповіддю, TIMEOUT (перевіряє щонайменше раз на 200 мс) або DISCONNECTED.
    std::unique_lock<std::mutex> lk(state_mtx_);
    cv_.wait(lk, [this] { return sync_done_; });
    out = sync_result_;
    sync_done_ = false;
    return true;
}

bool ClientCore::send_raw(const std::string& line, std::string& err) {
    if (!connected_) {
        err = "not connected";
        return false;
    }
    std::string data = line;
    if (data.empty() || data.back() != '\n') data += '\n';
    bool ok;
    int saved_errno = 0;
    {
        std::lock_guard<std::mutex> lk(write_mtx_);
        ok = send_all(fd_, data);
        if (!ok) saved_errno = errno;
    }
    if (!ok) {
        err = "send: " + errno_text(saved_errno);
        return false;
    }
    log("raw", "RAW", "SENT");
    return true;
}

// ------------------------------------------------------- завершення запиту
void ClientCore::finish_pending(const Response& r) {
    bool sync;
    {
        std::lock_guard<std::mutex> lk(state_mtx_);
        sync = pending_sync_;
        pending_id_ = 0;
        if (sync) {
            sync_result_ = r;
            sync_done_ = true;
        }
    }
    cv_.notify_all();   // будить call() і quit(), що чекає завершення запиту
    if (!sync && on_response) on_response(r);   // колбек — БЕЗ утримання mutex
}

void ClientCore::fail_pending_if(bool only_if_expired, ErrorCode code) {
    Response r;
    std::string op;
    {
        std::lock_guard<std::mutex> lk(state_mtx_);
        if (pending_id_ == 0) return;
        if (only_if_expired && Clock::now() < pending_deadline_) return;
        r.id = pending_id_;
        op = pending_op_;
    }
    r.ok = false;
    r.code = code;
    log(std::to_string(r.id), op, to_string(code));
    finish_pending(r);
}

// ---------------------------------------------------------- потік-читач
void ClientCore::reader_loop() {
    LineBuffer lb(kMaxResponseBytes);
    char buf[4096];
    std::string reason;

    for (;;) {
        // poll(): чекаємо, доки в сокеті з'являться дані, але не довше 200 мс —
        // щоб регулярно перевіряти тайм-аут незавершеного запиту.
        // Повертає: >0 — є подія; 0 — минув тайм-аут; -1 — помилка (EINTR — повтор).
        pollfd p{fd_, POLLIN, 0};
        int rc = ::poll(&p, 1, 200);
        if (rc < 0) {
            if (errno == EINTR) continue;
            reason = "poll: " + errno_text(errno);
            break;
        }
        fail_pending_if(true, ErrorCode::TIMEOUT);
        if (rc == 0) continue;

        // POLLIN, POLLHUP або POLLERR — що саме сталося, скаже recv().
        ssize_t n = recv_some(fd_, buf, sizeof(buf));
        if (n == 0) {   // peer закрив з'єднання (EOF)
            reason = stopping_ ? "closed by client" : "server closed connection";
            break;
        }
        if (n < 0) {
            reason = stopping_ ? "closed by client" : "recv: " + errno_text(errno);
            break;
        }

        // Один recv ≠ одне повідомлення: складаємо в буфер і виймаємо всі повні рядки.
        lb.append(buf, static_cast<std::size_t>(n));
        std::string line;
        for (;;) {
            LineBuffer::Status st = lb.pop_line(line);
            if (st == LineBuffer::Status::NeedMore) break;
            if (st == LineBuffer::Status::TooLong) {
                log("-", "FRAME", "TOO_LONG");
                continue;
            }
            handle_line(line);
        }
    }

    {
        std::lock_guard<std::mutex> lk(state_mtx_);
        connected_ = false;   // під mutex: send_request більше не зареєструє запит
    }
    fail_pending_if(false, ErrorCode::DISCONNECTED);
    log("-", "DISCONNECT", reason);
    if (on_disconnected) on_disconnected(reason);
}

void ClientCore::handle_line(const std::string& line) {
    // RES і EVT розрізняємо за першим полем. EVT може прийти будь-коли,
    // навіть між REQ і його RES, — тому читає окремий потік, а не код, що чекає вводу.
    if (starts_with(line, "RES;")) {
        Response r;
        if (!parse_response(line, r)) {
            log("-", "BAD_LINE", line);
            return;
        }
        bool match;
        std::string op;
        {
            std::lock_guard<std::mutex> lk(state_mtx_);
            match = pending_id_ != 0 && r.id == pending_id_;
            op = match ? pending_op_ : "?";
        }
        log(std::to_string(r.id), op, r.ok ? "OK" : std::string("ERR:") + to_string(r.code));
        if (match) {
            finish_pending(r);
        } else if (on_response) {
            on_response(r);   // RES на send_raw, запізніла після TIMEOUT або id 0
        }
    } else if (starts_with(line, "EVT;")) {
        Event e;
        if (!parse_event(line, e)) {
            log("-", "BAD_LINE", line);
            return;
        }
        log("EVT:" + e.type, e.type, e.data.empty() ? "" : e.data[0]);
        if (on_event) on_event(e);
    } else {
        log("-", "BAD_LINE", line);
    }
}

// ------------------------------------------------------------- закриття
void ClientCore::quit() {
    if (fd_ == -1) return;
    if (std::this_thread::get_id() == reader_.get_id()) {
        // Виклик із колбека: join самого себе неможливий. Лише будимо читача;
        // остаточно закриє деструктор або повторний quit() з іншого потоку.
        stopping_ = true;
        ::shutdown(fd_, SHUT_RDWR);
        return;
    }
    {
        // Якщо ще висить асинхронний запит — дочекатися його (не довше тайм-ауту).
        std::unique_lock<std::mutex> lk(state_mtx_);
        cv_.wait_for(lk, kRequestTimeout + std::chrono::seconds(1),
                     [this] { return pending_id_ == 0 || !connected_; });
    }
    stopping_ = true;
    if (connected_) {
        Response r;
        std::string err;
        call("QUIT", {}, r, err);   // OK, TIMEOUT чи DISCONNECTED — далі однаково закриваємо
    }
    close();
}

void ClientCore::close() {
    if (fd_ == -1) return;
    stopping_ = true;
    // shutdown(SHUT_RDWR): закрити обидва напрямки TCP. Заблокований у poll/recv
    // потік-читач одразу прокинеться (recv поверне 0) і вийде з циклу.
    // На відміну від close(), дескриптор лишається дійсним — читач не
    // звернеться до вже закритого (чи повторно виданого ОС) номера fd.
    ::shutdown(fd_, SHUT_RDWR);   // ENOTCONN, якщо сервер уже закрив, — не страшно
    if (reader_.joinable() && std::this_thread::get_id() != reader_.get_id()) reader_.join();
    // close(): звільнити дескриптор. Лише ПІСЛЯ join, коли читач його вже не використовує.
    if (::close(fd_) < 0) std::perror("close");
    fd_ = -1;
    connected_ = false;
}

}  // namespace ib
