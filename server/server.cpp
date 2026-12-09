#include "server.h"

#include <arpa/inet.h>
#include <cerrno>
#include <cstring>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include "line_buffer.h"
#include "net_io.h"
#include "protocol.h"

namespace {

constexpr std::size_t kMaxRequest = 512;  // разом із '\n'
constexpr int kSendTimeoutSec = 2;        // повільного клієнта від'єднуємо

bool is_positive_int(const std::string& s) {
    if (s.empty() || s.size() > 9 || s[0] == '0') return false;
    for (char c : s)
        if (c < '0' || c > '9') return false;
    return true;
}

// A, B, C або L1…L10.
bool valid_client_id(const std::string& s) {
    if (s == "A" || s == "B" || s == "C") return true;
    if (s.size() < 2 || s[0] != 'L' || !is_positive_int(s.substr(1))) return false;
    int n = std::stoi(s.substr(1));
    return n >= 1 && n <= 10;
}

bool valid_token(const std::string& s) {
    return !s.empty() && s.size() <= 64 && s.find_first_of(",|") == std::string::npos;
}

Outcome err(const std::string& code) { return Outcome{false, code, {}}; }

std::string errno_text(int e) { return std::strerror(e); }

}  // namespace

Server::Server(int port, Board& board, HelperLink& helper, Journal& journal)
    : port_(port), board_(board), helper_(helper), journal_(journal) {}

// ---------------------------------------------------------------------
// Слухальний сокет: лише 127.0.0.1, назовні служба не відкривається.
// ---------------------------------------------------------------------
bool Server::listen_local() {
    // SOCK_CLOEXEC: дескриптор не успадкує дочірній процес (TallyService) після exec.
    listen_fd_ = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (listen_fd_ < 0) {
        journal_.log("-", "-", "socket", errno_text(errno));
        return false;
    }
    int yes = 1;  // дозволяє одразу перезапустити сервер на тому самому порту
    if (setsockopt(listen_fd_, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof yes) < 0)
        journal_.log("-", "-", "setsockopt", errno_text(errno));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(static_cast<uint16_t>(port_));  // порядок байтів мережі
    if (inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr) != 1) {
        journal_.log("-", "-", "inet_pton", "failed");
        return false;
    }
    if (bind(listen_fd_, reinterpret_cast<const sockaddr*>(&addr), sizeof addr) < 0) {
        journal_.log("-", "-", "bind", errno_text(errno));
        return false;
    }
    if (listen(listen_fd_, 16) < 0) {
        journal_.log("-", "-", "listen", errno_text(errno));
        return false;
    }
    journal_.log("-", "-", "LISTEN", "127.0.0.1:" + std::to_string(port_));
    return true;
}

// ---------------------------------------------------------------------
// Цикл accept. poll() з тайм-аутом 200 мс, щоб періодично перевіряти
// прапорець завершення (accept() сам по собі блокувався б назавжди).
// ---------------------------------------------------------------------
void Server::run(const volatile std::sig_atomic_t& stop_flag) {
    while (!stop_flag) {
        pollfd p{listen_fd_, POLLIN, 0};
        int r = poll(&p, 1, 200);
        if (r < 0) {
            if (errno == EINTR) continue;  // прийшов сигнал — перевіримо stop_flag
            journal_.log("-", "-", "poll", errno_text(errno));
            break;
        }
        if (r == 0) continue;

        int fd = accept4(listen_fd_, nullptr, nullptr, SOCK_CLOEXEC);
        if (fd < 0) {
            if (errno != EINTR && errno != ECONNABORTED && errno != EAGAIN)
                journal_.log("-", "-", "accept", errno_text(errno));
            continue;
        }
        // Тайм-аут запису: якщо клієнт не читає, send() не висітиме вічно.
        timeval tv{kSendTimeoutSec, 0};
        if (setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv) < 0)
            journal_.log("-", "-", "setsockopt", errno_text(errno));

        auto c = std::make_shared<Conn>();
        c->fd = fd;
        {
            std::lock_guard<std::mutex> lk(reg_mu_);
            all_.push_back(c);
        }
        journal_.log("-", "-", "CONNECT", "fd=" + std::to_string(fd));
        threads_.emplace_back(&Server::client_thread, this, c);  // потік на клієнта
    }

    // Завершення: більше не приймаємо, розбуджуємо всі потоки клієнтів.
    close(listen_fd_);
    listen_fd_ = -1;
    {
        std::lock_guard<std::mutex> lk(reg_mu_);
        for (auto& c : all_) kick(*c);
    }
    for (auto& t : threads_) t.join();
    journal_.log("-", "-", "STOP", "all client threads joined");
}

// ---------------------------------------------------------------------
// Потік одного клієнта: читає байти, ріже на рядки, обробляє запити.
// ---------------------------------------------------------------------
void Server::client_thread(std::shared_ptr<Conn> c) {
    LineBuffer lb(kMaxRequest);
    char buf[1024];
    std::string reason = "EOF";
    bool done = false;

    while (!done) {
        ssize_t n = recv(c->fd, buf, sizeof buf, 0);
        if (n < 0 && errno == EINTR) continue;
        if (n == 0) break;  // клієнт закрив з'єднання (або нас розбудили shutdown())
        if (n < 0) {
            reason = "recv: " + errno_text(errno);
            break;
        }
        lb.append(buf, static_cast<std::size_t>(n));

        // В одному recv() може бути кілька рядків — обробляємо всі.
        std::string line;
        for (;;) {
            auto st = lb.pop_line(line);
            if (st == LineBuffer::Status::NeedMore) break;
            if (st == LineBuffer::Status::TooLong) {
                send_line(*c, "RES;0;ERR;BAD_REQUEST");
                reason = "request too long";
                done = true;
                break;
            }
            Reply r = process(c, line);
            if (!r.events.empty()) broadcast(r.events);
            journal_.log(c->client_id.empty() ? "-" : c->client_id, r.req_id, r.op, r.line);
            if (!send_line(*c, r.line)) {
                reason = "send failed";
                done = true;
                break;
            }
            if (r.quit) {
                reason = "QUIT";
                done = true;
                break;
            }
        }
    }

    // Прибрати клієнта з реєстру — лише якщо там саме це з'єднання.
    if (!c->client_id.empty()) {
        std::lock_guard<std::mutex> lk(reg_mu_);
        auto it = by_id_.find(c->client_id);
        if (it != by_id_.end() && it->second == c) by_id_.erase(it);
    }
    close_conn(*c);
    journal_.log(c->client_id.empty() ? "-" : c->client_id, "-", "DISCONNECT", reason);
}

// ---------------------------------------------------------------------
// Розбір і виконання одного запиту: REQ;<id>;<client>;<OP>;<args...>
// ---------------------------------------------------------------------
Server::Reply Server::process(const std::shared_ptr<Conn>& c, const std::string& line) {
    Reply r;
    std::vector<std::string> f = split(line, ';');
    r.req_id = (f.size() >= 2 && is_positive_int(f[1])) ? f[1] : "0";
    r.op = f.size() >= 4 ? f[3] : "?";

    auto finish = [&](const Outcome& o) {
        r.line = "RES;" + r.req_id + (o.ok ? ";OK" : ";ERR") + (o.data.empty() ? "" : ";" + o.data);
        r.events.insert(r.events.end(), o.events.begin(), o.events.end());
        return r;
    };

    if (f.size() < 4 || f[0] != "REQ" || r.req_id == "0") return finish(err("BAD_REQUEST"));
    const std::string& cid = f[2];
    const std::string& op = f[3];
    std::vector<std::string> args(f.begin() + 4, f.end());

    // HELLO прив'язує client_id до цього з'єднання.
    if (op == "HELLO") {
        if (!args.empty() || !valid_client_id(cid)) return finish(err("BAD_REQUEST"));
        if (!c->client_id.empty()) return finish(err("BAD_STATE"));  // повторний HELLO
        {
            std::lock_guard<std::mutex> lk(reg_mu_);
            if (by_id_.count(cid)) return finish(err("DUPLICATE"));  // ID уже під'єднаний
            by_id_[cid] = c;
        }
        c->client_id = cid;
        Outcome o = board_.hello_info();
        o.data = std::to_string(getpid()) + ";" + o.data;  // PID сервера — для T1
        return finish(o);
    }

    if (c->client_id.empty()) return finish(err("BAD_STATE"));  // спершу HELLO
    if (cid != c->client_id) return finish(err("BAD_REQUEST"));

    if (op == "START") return finish(board_.start(cid, args));
    if (op == "ADD") return finish(do_add(cid, args));
    if (op == "VOTE") return finish(board_.vote(cid, args));
    if (op == "LIST") return finish(args.empty() ? board_.list() : err("BAD_REQUEST"));
    if (op == "RESULTS") return finish(args.empty() ? board_.results() : err("BAD_REQUEST"));
    if (op == "PROBE") {
        if (args.size() != 1 || !valid_token(args[0])) return finish(err("BAD_REQUEST"));
        // PROBE проходить через другий IPC: сервер -> pipe -> TallyService -> ACK.
        if (!helper_.probe(args[0])) return finish(err("HELPER_ERROR"));
        return finish(Outcome{true, args[0], {}});
    }
    if (op == "QUIT") {
        if (!args.empty()) return finish(err("BAD_REQUEST"));
        r.quit = true;
        return finish(Outcome{});
    }
    return finish(err("UNKNOWN_OP"));
}

// ADD: зарезервувати ID -> отримати ACK від TallyService (без mutex дошки!)
// -> зробити ідею видимою. Якщо помічник не відповів — скасувати резерв.
Outcome Server::do_add(const std::string& client, const std::vector<std::string>& args) {
    std::string id;
    Outcome begin = board_.add_begin(client, args, id);
    if (!begin.ok) return begin;

    if (!helper_.add_idea(id, client)) {
        board_.add_rollback(id);
        journal_.log(client, "-", "ADD", "helper did not ACK " + id);
        Outcome e = err("HELPER_ERROR");
        e.events = std::move(begin.events);
        return e;
    }
    Outcome commit = board_.add_commit(id);
    commit.events.insert(commit.events.begin(), begin.events.begin(), begin.events.end());
    return commit;
}

// ---------------------------------------------------------------------
// Розсилка подій. Список отримувачів копіюємо під reg_mu_, а надсилаємо
// вже без нього: повільний клієнт не блокує реєстр для інших.
// ---------------------------------------------------------------------
void Server::broadcast(const std::vector<Event>& events) {
    for (const auto& ev : events) {
        journal_.log("-", "EVT", ev.line.substr(4, ev.line.find(';', 4) - 4), ev.line);
        std::vector<std::shared_ptr<Conn>> targets;
        {
            std::lock_guard<std::mutex> lk(reg_mu_);
            for (const auto& kv : by_id_)
                if (kv.first != ev.skip_client) targets.push_back(kv.second);
        }
        for (const auto& t : targets) {
            if (!send_line(*t, ev.line)) {
                journal_.log(t->client_id, "EVT", "SEND_FAIL", "slow or broken client, disconnecting");
                kick(*t);
            }
        }
    }
}

bool Server::send_line(Conn& c, const std::string& line) {
    std::lock_guard<std::mutex> lk(c.write_mu);
    if (c.closed) return false;
    return send_all(c.fd, line + "\n");
}

void Server::kick(Conn& c) {
    std::lock_guard<std::mutex> lk(c.write_mu);
    if (!c.closed) shutdown(c.fd, SHUT_RDWR);  // recv() у потоці клієнта поверне 0
}

void Server::close_conn(Conn& c) {
    // close() під write_mu: інший потік не запише в уже закритий
    // (і, можливо, повторно виданий ядром) номер дескриптора.
    std::lock_guard<std::mutex> lk(c.write_mu);
    if (!c.closed) {
        close(c.fd);
        c.closed = true;
    }
}
