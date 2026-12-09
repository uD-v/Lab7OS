// server/helper_link.cpp — справжній зв'язок із TallyService через два анонімні pipe.
// Власник — Бекенд-2. Інтерфейс — у helper_link.h.
//
//   сервер --[command pipe]--> stdin  помічника
//   сервер <--[reply pipe]---- stdout помічника
#include "helper_link.h"

#include <atomic>
#include <cerrno>
#include <chrono>
#include <climits>
#include <condition_variable>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <thread>

#include <fcntl.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

namespace {

constexpr std::chrono::seconds kReplyTimeout(10);  // скільки чекаємо відповідь помічника
constexpr std::chrono::seconds kStopGrace(3);      // скільки даємо помічнику завершитись після END
constexpr std::size_t kMaxFrame = 4096;            // межа довжини відповіді

std::vector<std::string> split(const std::string& s, char sep) {
    std::vector<std::string> parts;
    std::size_t start = 0;
    while (true) {
        std::size_t pos = s.find(sep, start);
        if (pos == std::string::npos) {
            parts.push_back(s.substr(start));
            break;
        }
        parts.push_back(s.substr(start, pos - start));
        start = pos + 1;
    }
    return parts;
}

// Поле протоколу: непорожнє, без ';' CR LF (інакше зламаємо кадр).
bool field_ok(const std::string& s) {
    if (s.empty()) return false;
    return s.find_first_of(";\r\n") == std::string::npos;
}

}  // namespace

// Уся реальна робота — тут. Публічні методи HelperLink просто пересилають виклики сюди.
struct HelperLink::Impl {
    LogFn log_fn;

    std::mutex io_mtx;          // серіалізує весь обмін «запит -> відповідь» (і start/stop)
    bool started = false;       // під io_mtx
    std::atomic<pid_t> pid_{-1};
    int cmd_fd = -1;            // кінець запису: сервер -> помічник
    int reply_fd = -1;          // кінець читання: помічник -> сервер
    std::thread reader;

    std::mutex m;               // захищає slot/has_slot і разом з cv — зміну alive_
    std::condition_variable cv;
    std::string slot;           // остання відповідь, яку прочитав потік-читач
    bool has_slot = false;
    std::atomic<bool> alive_{false};   // змінюється лише під m
    std::atomic<bool> broken{false};   // тайм-аут: потік відповідей розсинхронізовано

    void log(const std::string& op, const std::string& result) const {
        if (log_fn) log_fn(op, result);
    }

    bool is_alive() const { return alive_.load() && !broken.load(); }

    bool start(const std::string& helper_path);
    bool probe_locked(const std::string& token);
    bool probe(const std::string& token);
    bool add_idea(const std::string& idea_id, const std::string& author);
    std::optional<std::string> tally(const std::vector<Ballot>& ballots);
    void stop();
    void stop_locked();

    bool exchange_locked(const std::string& request, std::string& reply);
    bool send_line(const std::string& line);
    bool wait_reply(std::string& out);
    void clear_slot();
    void mark_dead();
    void reader_loop();
    void reap(bool saw_eof);
};

// ======================= запуск =======================

bool HelperLink::Impl::start(const std::string& helper_path) {
    std::lock_guard<std::mutex> io(io_mtx);
    if (started) return false;

    // Запис у pipe, який закрила інша сторона, породжує SIGPIPE (вбиває процес).
    // Сервер це вже вимикає, але дублюємо: тоді замість смерті отримаємо EPIPE.
    signal(SIGPIPE, SIG_IGN);

    // pipe2(fd, O_CLOEXEC): fd[0] — читання, fd[1] — запис. O_CLOEXEC означає, що
    // дескриптор сам закриється при exec(), тож зайві копії не потраплять у помічника.
    int cmd[2];  // сервер пише в cmd[1], помічник читає з cmd[0]
    int rep[2];  // помічник пише в rep[1], сервер читає з rep[0]
    if (pipe2(cmd, O_CLOEXEC) == -1) {
        int e = errno;
        log("START", std::string("pipe2(command) failed: ") + std::strerror(e));
        return false;
    }
    if (pipe2(rep, O_CLOEXEC) == -1) {
        int e = errno;
        close(cmd[0]);
        close(cmd[1]);
        log("START", std::string("pipe2(reply) failed: ") + std::strerror(e));
        return false;
    }

    // fork() створює копію процесу. У батька повертає PID дитини, у дитини — 0, -1 при помилці.
    pid_t child = fork();
    if (child == -1) {
        int e = errno;
        close(cmd[0]);
        close(cmd[1]);
        close(rep[0]);
        close(rep[1]);
        log("START", std::string("fork failed: ") + std::strerror(e));
        return false;
    }

    if (child == 0) {
        // ---- ДИТИНА. Тут дозволені лише прості async-signal-safe виклики. ----
        // dup2(old, new): робить new копією old. Тепер fd 0 = читання команд, fd 1 = запис відповідей.
        // (dup2 не копіює прапорець CLOEXEC, тож fd 0 і 1 переживуть exec.)
        if (dup2(cmd[0], STDIN_FILENO) == -1) _exit(126);
        if (dup2(rep[1], STDOUT_FILENO) == -1) _exit(126);
        // Закриваємо всі чотири оригінали: інакше помічник тримав би зайві кінці pipe.
        close(cmd[0]);
        close(cmd[1]);
        close(rep[0]);
        close(rep[1]);
        // execl замінює образ процесу на помічника. Якщо повернулась — це вже помилка.
        execl(helper_path.c_str(), helper_path.c_str(), static_cast<char*>(nullptr));
        static const char msg[] = "helper_link: execl failed\n";
        ssize_t ignored = write(STDERR_FILENO, msg, sizeof msg - 1);
        (void)ignored;
        _exit(127);
    }

    // ---- БАТЬКО ----
    // Закриваємо кінці, які належать дитині. Якщо цього не зробити, EOF на reply-pipe
    // ніколи не настане (ми самі тримаємо відкритий кінець запису) — читач зависне.
    close(cmd[0]);
    close(rep[1]);
    cmd_fd = cmd[1];
    reply_fd = rep[0];
    pid_ = child;
    started = true;
    broken = false;
    clear_slot();
    {
        std::lock_guard<std::mutex> lk(m);
        alive_ = true;
    }
    reader = std::thread(&Impl::reader_loop, this);
    log("START", "pid=" + std::to_string(child));

    // Перевірка, що exec вдався і помічник відповідає. Якщо exec не вдався, дитина
    // виходить з кодом 127, reply-pipe дає EOF, і ми одразу дізнаємось про це.
    if (!probe_locked("init")) {
        log("START", "helper did not answer PROBE");
        stop_locked();
        return false;
    }
    return true;
}

// ======================= запити =======================

bool HelperLink::Impl::probe(const std::string& token) {
    std::lock_guard<std::mutex> io(io_mtx);
    return probe_locked(token);
}

bool HelperLink::Impl::probe_locked(const std::string& token) {
    if (!field_ok(token)) {
        log("PROBE", "bad token");
        return false;
    }
    std::string reply;
    if (!exchange_locked("PROBE;" + token, reply)) {
        log("PROBE", "failed");
        return false;
    }
    bool ok = (reply == "ACK;" + token);
    log("PROBE", ok ? "ok" : "unexpected reply: " + reply);
    return ok;
}

bool HelperLink::Impl::add_idea(const std::string& idea_id, const std::string& author) {
    if (!field_ok(idea_id) || !field_ok(author)) {
        log("IDEA", "bad field");
        return false;
    }
    std::lock_guard<std::mutex> io(io_mtx);
    std::string reply;
    if (!exchange_locked("IDEA;" + idea_id + ";" + author, reply)) {
        log("IDEA", "failed");
        return false;
    }
    bool ok = (reply == "ACK;" + idea_id);
    log("IDEA", ok ? idea_id : "unexpected reply: " + reply);
    return ok;
}

std::optional<std::string> HelperLink::Impl::tally(const std::vector<Ballot>& ballots) {
    // Спершу перевіряємо дані, щоб не надсилати помічнику сміття.
    for (const Ballot& b : ballots) {
        if (!field_ok(b.client_id)) {
            log("TALLY", "bad client_id");
            return std::nullopt;
        }
        for (const std::string& id : b.idea_ids) {
            if (!field_ok(id) || id.find(',') != std::string::npos) {
                log("TALLY", "bad idea id");
                return std::nullopt;
            }
        }
    }

    // Тримаємо io_mtx увесь час: BALLOT-и і TALLY мають іти підряд, без чужого PROBE між ними.
    std::lock_guard<std::mutex> io(io_mtx);
    if (!is_alive()) {
        log("TALLY", "helper not alive");
        return std::nullopt;
    }
    clear_slot();
    for (const Ballot& b : ballots) {
        std::string ids;
        for (const std::string& id : b.idea_ids) {
            if (!ids.empty()) ids += ',';
            ids += id;
        }
        if (!send_line("BALLOT;" + b.client_id + ";" + ids)) {  // BALLOT без відповіді
            log("TALLY", "send BALLOT failed");
            return std::nullopt;
        }
    }
    if (!send_line("TALLY")) {
        log("TALLY", "send TALLY failed");
        return std::nullopt;
    }
    std::string reply;
    if (!wait_reply(reply)) {
        log("TALLY", "no reply");
        return std::nullopt;
    }

    // Очікуємо RANK;<рейтинг>;<total>
    std::vector<std::string> f = split(reply, ';');
    if (f.size() != 3 || f[0] != "RANK") {
        log("TALLY", "helper error: " + reply);
        return std::nullopt;
    }
    char* end = nullptr;
    long total = std::strtol(f[2].c_str(), &end, 10);
    if (f[2].empty() || *end != '\0' || total < 0) {
        log("TALLY", "bad total in: " + reply);
        return std::nullopt;
    }
    log("TALLY", reply);
    return reply.substr(5);  // усе після "RANK;" -> "I3=3,I4=2,I1=1,I2=1;7"
}

// ======================= обмін =======================

// Викликати лише під io_mtx. Надсилає один рядок і чекає один рядок у відповідь.
bool HelperLink::Impl::exchange_locked(const std::string& request, std::string& reply) {
    if (!is_alive()) return false;
    clear_slot();
    if (!send_line(request)) return false;
    return wait_reply(reply);
}

// Запис у command-pipe. write() може записати менше, ніж просили, тому цикл.
bool HelperLink::Impl::send_line(const std::string& line) {
    const std::string data = line + "\n";
    std::size_t off = 0;
    while (off < data.size()) {
        ssize_t n = write(cmd_fd, data.data() + off, data.size() - off);
        if (n == -1) {
            int e = errno;  // зберігаємо errno одразу
            if (e == EINTR) continue;
            if (e == EPIPE) mark_dead();  // читач (помічник) закрив pipe -> він мертвий
            log("WRITE", std::string("write failed: ") + std::strerror(e));
            return false;
        }
        off += static_cast<std::size_t>(n);
    }
    return true;
}

// Чекає відповідь від потоку-читача. Тайм-аут рахуємо по steady_clock.
bool HelperLink::Impl::wait_reply(std::string& out) {
    std::unique_lock<std::mutex> lk(m);
    const auto deadline = std::chrono::steady_clock::now() + kReplyTimeout;
    cv.wait_until(lk, deadline, [this] { return has_slot || !alive_.load(); });
    if (has_slot) {
        out = std::move(slot);
        has_slot = false;
        return true;
    }
    bool timed_out = alive_.load();  // відповіді немає, але процес «живий» -> тайм-аут
    if (timed_out) broken = true;    // пізня відповідь розсинхронізувала б наступні запити
    lk.unlock();
    log("WAIT", timed_out ? "timeout" : "helper died");
    return false;
}

void HelperLink::Impl::clear_slot() {
    std::lock_guard<std::mutex> lk(m);
    has_slot = false;
    slot.clear();
}

void HelperLink::Impl::mark_dead() {
    {
        std::lock_guard<std::mutex> lk(m);
        alive_ = false;
    }
    cv.notify_all();
}

// ======================= потік-читач =======================

void HelperLink::Impl::reader_loop() {
    std::string buf;  // pipe — потік байтів: накопичуємо й ріжемо по '\n'
    char tmp[512];
    bool saw_eof = false;
    for (;;) {
        ssize_t n = read(reply_fd, tmp, sizeof tmp);
        if (n == -1) {
            int e = errno;
            if (e == EINTR) continue;
            log("READ", std::string("read failed: ") + std::strerror(e));
            break;
        }
        if (n == 0) {  // EOF: усі копії кінця запису закрито -> помічник завершився
            log("READ", "EOF from helper");
            saw_eof = true;
            break;
        }
        buf.append(tmp, static_cast<std::size_t>(n));
        std::size_t pos;
        while ((pos = buf.find('\n')) != std::string::npos) {
            std::string line = buf.substr(0, pos);
            buf.erase(0, pos + 1);
            if (!line.empty() && line.back() == '\r') line.pop_back();
            {
                std::lock_guard<std::mutex> lk(m);
                slot = std::move(line);
                has_slot = true;
            }
            cv.notify_all();
        }
        if (buf.size() >= kMaxFrame) {
            log("READ", "frame too long");
            break;
        }
    }
    mark_dead();  // alive_ = false і розбудити всіх, хто чекає
    reap(saw_eof);
}

// Забрати статус завершеного помічника (waitpid), щоб він не лишався зомбі
// до кінця роботи сервера (T6). Викликає лише потік-читач, рівно один раз.
// EOF на reply-pipe означає, що помічник закрив stdout, тобто завершується.
// Якщо читач вийшов з іншої причини (помилка read, завеликий кадр), протокол
// уже зламаний — добиваємо помічника, інакше waitpid чекав би вічно.
void HelperLink::Impl::reap(bool saw_eof) {
    pid_t p = pid_.load();
    if (p <= 0) return;
    if (!saw_eof) kill(p, SIGKILL);
    int status = 0;
    pid_t r;
    do {
        r = waitpid(p, &status, 0);
    } while (r == -1 && errno == EINTR);

    if (r == -1) {
        int e = errno;
        log("STOP", std::string("waitpid failed: ") + std::strerror(e));
    } else if (WIFEXITED(status)) {
        log("STOP", "helper exit code " + std::to_string(WEXITSTATUS(status)));
    } else if (WIFSIGNALED(status)) {
        log("STOP", "helper killed by signal " + std::to_string(WTERMSIG(status)));
    } else {
        log("STOP", "helper ended, status " + std::to_string(status));
    }
}

// ======================= зупинка =======================

void HelperLink::Impl::stop() {
    std::lock_guard<std::mutex> io(io_mtx);
    stop_locked();
}

void HelperLink::Impl::stop_locked() {
    if (!started) return;

    if (alive_.load()) send_line("END");  // ввічливо просимо завершитись
    // Закриваємо кінець запису: помічник побачить EOF на stdin навіть якщо END не дійшов.
    if (cmd_fd != -1) {
        close(cmd_fd);
        cmd_fd = -1;
    }

    // Чекаємо, поки потік-читач побачить EOF (помічник вийшов). Якщо завис — SIGKILL.
    {
        std::unique_lock<std::mutex> lk(m);
        bool exited = cv.wait_until(lk, std::chrono::steady_clock::now() + kStopGrace,
                                    [this] { return !alive_.load(); });
        if (!exited) {
            lk.unlock();
            log("STOP", "helper did not exit, sending SIGKILL");
            kill(pid_.load(), SIGKILL);
        }
    }

    // join читача: він дочитує pipe до EOF і сам забирає статус помічника (waitpid).
    // Тому після join помічник гарантовано прибраний і зомбі не лишається.
    if (reader.joinable()) reader.join();
    if (reply_fd != -1) {
        close(reply_fd);
        reply_fd = -1;
    }
    started = false;
    pid_ = -1;
}

// ======================= публічний інтерфейс =======================

HelperLink::HelperLink() : impl_(new Impl) {}
HelperLink::~HelperLink() { stop(); }

bool HelperLink::start(const std::string& path) { return impl_->start(path); }
bool HelperLink::probe(const std::string& token) { return impl_->probe(token); }
bool HelperLink::add_idea(const std::string& idea_id, const std::string& author) {
    return impl_->add_idea(idea_id, author);
}
std::optional<std::string> HelperLink::tally(const std::vector<Ballot>& ballots) {
    return impl_->tally(ballots);
}
bool HelperLink::alive() const { return impl_->is_alive(); }
pid_t HelperLink::pid() const { return impl_->pid_.load(); }
void HelperLink::stop() { impl_->stop(); }
void HelperLink::set_logger(LogFn log) { impl_->log_fn = std::move(log); }

std::string HelperLink::sibling_path(const std::string& name) {
    char buf[PATH_MAX];
    // /proc/self/exe — символьне посилання на виконуваний файл поточного процесу.
    ssize_t n = readlink("/proc/self/exe", buf, sizeof buf - 1);
    if (n == -1) return "./" + name;
    buf[n] = '\0';
    std::string path(buf);
    std::size_t slash = path.rfind('/');
    if (slash == std::string::npos) return "./" + name;
    return path.substr(0, slash + 1) + name;
}