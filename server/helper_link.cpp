// server/helper_link.cpp — див. helper_link.h (Бекенд-2)
#include "helper_link.h"

#include <cerrno>
#include <chrono>
#include <climits>
#include <csignal>
#include <cstdlib>
#include <cstring>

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

// "I3=3,I4=2,I1=1,I2=1" -> "I3,I4,I1"
std::string top3_from(const std::string& ranking) {
    std::string out;
    if (ranking.empty()) return out;
    std::vector<std::string> items = split(ranking, ',');
    for (std::size_t i = 0; i < items.size() && i < 3; ++i) {
        std::string id = items[i].substr(0, items[i].find('='));
        if (!out.empty()) out += ',';
        out += id;
    }
    return out;
}

}  // namespace

HelperLink::HelperLink(LogFn log) : log_(std::move(log)) {}

HelperLink::~HelperLink() { stop(); }

void HelperLink::log(const std::string& op, const std::string& result) const {
    if (log_) log_(op, result);
}

bool HelperLink::alive() const { return alive_.load() && !broken_.load(); }

// ======================= запуск =======================

bool HelperLink::start(const std::string& helper_path) {
    std::lock_guard<std::mutex> io(io_mtx_);
    if (started_) return false;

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
    pid_t pid = fork();
    if (pid == -1) {
        int e = errno;
        close(cmd[0]);
        close(cmd[1]);
        close(rep[0]);
        close(rep[1]);
        log("START", std::string("fork failed: ") + std::strerror(e));
        return false;
    }

    if (pid == 0) {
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
    cmd_fd_ = cmd[1];
    reply_fd_ = rep[0];
    pid_ = pid;
    started_ = true;
    broken_ = false;
    clear_slot();
    {
        std::lock_guard<std::mutex> lk(m_);
        alive_ = true;
    }
    reader_ = std::thread(&HelperLink::reader_loop, this);
    log("START", "pid=" + std::to_string(pid));

    // Перевірка, що exec вдався і помічник відповідає. Якщо exec не вдався, дитина
    // виходить з кодом 127, reply-pipe дає EOF, і ми одразу дізнаємось про це.
    if (!probe_locked("init")) {
        log("START", "helper did not answer PROBE");
        stop_locked();
        return false;
    }
    return true;
}

// ======================= публічні запити =======================

bool HelperLink::probe(const std::string& token) {
    std::lock_guard<std::mutex> io(io_mtx_);
    return probe_locked(token);
}

bool HelperLink::probe_locked(const std::string& token) {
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

bool HelperLink::add_idea(const std::string& idea_id, const std::string& author) {
    if (!field_ok(idea_id) || !field_ok(author)) {
        log("IDEA", "bad field");
        return false;
    }
    std::lock_guard<std::mutex> io(io_mtx_);
    std::string reply;
    if (!exchange_locked("IDEA;" + idea_id + ";" + author, reply)) {
        log("IDEA", "failed");
        return false;
    }
    bool ok = (reply == "ACK;" + idea_id);
    log("IDEA", ok ? idea_id : "unexpected reply: " + reply);
    return ok;
}

bool HelperLink::tally(const std::vector<Ballot>& ballots, TallyResult& result) {
    // Спершу перевіряємо дані, щоб не надсилати помічнику сміття.
    for (const Ballot& b : ballots) {
        if (!field_ok(b.client_id)) {
            log("TALLY", "bad client_id");
            return false;
        }
        for (const std::string& id : b.idea_ids) {
            if (!field_ok(id) || id.find(',') != std::string::npos) {
                log("TALLY", "bad idea id");
                return false;
            }
        }
    }

    // Тримаємо io_mtx_ увесь час: BALLOT-и і TALLY мають іти підряд, без чужого PROBE між ними.
    std::lock_guard<std::mutex> io(io_mtx_);
    if (!alive()) {
        log("TALLY", "helper not alive");
        return false;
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
            return false;
        }
    }
    if (!send_line("TALLY")) {
        log("TALLY", "send TALLY failed");
        return false;
    }
    std::string reply;
    if (!wait_reply(reply)) {
        log("TALLY", "no reply");
        return false;
    }

    std::vector<std::string> f = split(reply, ';');
    if (f.size() != 3 || f[0] != "RANK") {
        log("TALLY", "helper error: " + reply);
        return false;
    }
    char* end = nullptr;
    long total = std::strtol(f[2].c_str(), &end, 10);
    if (f[2].empty() || *end != '\0' || total < 0) {
        log("TALLY", "bad total in: " + reply);
        return false;
    }
    result.ranking = f[1];
    result.total_votes = static_cast<int>(total);
    result.top3 = top3_from(f[1]);
    log("TALLY", reply);
    return true;
}

// ======================= обмін =======================

// Викликати лише під io_mtx_. Надсилає один рядок і чекає один рядок у відповідь.
bool HelperLink::exchange_locked(const std::string& request, std::string& reply) {
    if (!alive()) return false;
    clear_slot();
    if (!send_line(request)) return false;
    return wait_reply(reply);
}

// Запис у command-pipe. write() може записати менше, ніж просили, тому цикл.
bool HelperLink::send_line(const std::string& line) {
    const std::string data = line + "\n";
    std::size_t off = 0;
    while (off < data.size()) {
        ssize_t n = write(cmd_fd_, data.data() + off, data.size() - off);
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
bool HelperLink::wait_reply(std::string& out) {
    std::unique_lock<std::mutex> lk(m_);
    const auto deadline = std::chrono::steady_clock::now() + kReplyTimeout;
    cv_.wait_until(lk, deadline, [this] { return has_slot_ || !alive_.load(); });
    if (has_slot_) {
        out = std::move(slot_);
        has_slot_ = false;
        return true;
    }
    bool timed_out = alive_.load();  // відповіді немає, але процес «живий» -> тайм-аут
    if (timed_out) broken_ = true;   // пізня відповідь розсинхронізувала б наступні запити
    lk.unlock();
    log("WAIT", timed_out ? "timeout" : "helper died");
    return false;
}

void HelperLink::clear_slot() {
    std::lock_guard<std::mutex> lk(m_);
    has_slot_ = false;
    slot_.clear();
}

void HelperLink::mark_dead() {
    {
        std::lock_guard<std::mutex> lk(m_);
        alive_ = false;
    }
    cv_.notify_all();
}

// ======================= потік-читач =======================

void HelperLink::reader_loop() {
    std::string buf;  // pipe — потік байтів: накопичуємо й ріжемо по '\n'
    char tmp[512];
    for (;;) {
        ssize_t n = read(reply_fd_, tmp, sizeof tmp);
        if (n == -1) {
            int e = errno;
            if (e == EINTR) continue;
            log("READ", std::string("read failed: ") + std::strerror(e));
            break;
        }
        if (n == 0) {  // EOF: усі копії кінця запису закрито -> помічник завершився
            log("READ", "EOF from helper");
            break;
        }
        buf.append(tmp, static_cast<std::size_t>(n));
        std::size_t pos;
        while ((pos = buf.find('\n')) != std::string::npos) {
            std::string line = buf.substr(0, pos);
            buf.erase(0, pos + 1);
            if (!line.empty() && line.back() == '\r') line.pop_back();
            {
                std::lock_guard<std::mutex> lk(m_);
                slot_ = std::move(line);
                has_slot_ = true;
            }
            cv_.notify_all();
        }
        if (buf.size() >= kMaxFrame) {
            log("READ", "frame too long");
            break;
        }
    }
    mark_dead();  // alive_ = false і розбудити всіх, хто чекає
}

// ======================= зупинка =======================

void HelperLink::stop() {
    std::lock_guard<std::mutex> io(io_mtx_);
    stop_locked();
}

void HelperLink::stop_locked() {
    if (!started_) return;

    if (alive_.load()) send_line("END");  // ввічливо просимо завершитись
    // Закриваємо кінець запису: помічник побачить EOF на stdin навіть якщо END не дійшов.
    if (cmd_fd_ != -1) {
        close(cmd_fd_);
        cmd_fd_ = -1;
    }

    // Чекаємо, поки потік-читач побачить EOF (помічник вийшов). Якщо завис — SIGKILL.
    {
        std::unique_lock<std::mutex> lk(m_);
        bool exited = cv_.wait_until(lk, std::chrono::steady_clock::now() + kStopGrace,
                                     [this] { return !alive_.load(); });
        if (!exited) {
            lk.unlock();
            log("STOP", "helper did not exit, sending SIGKILL");
            kill(pid_, SIGKILL);
        }
    }

    // Спершу join читача (він дочитує pipe до EOF), і лише потім waitpid:
    // так дитина не заблокується на повному pipe, поки ми чекаємо її завершення.
    if (reader_.joinable()) reader_.join();
    if (reply_fd_ != -1) {
        close(reply_fd_);
        reply_fd_ = -1;
    }

    int status = 0;
    pid_t r;
    do {
        r = waitpid(pid_, &status, 0);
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
    started_ = false;
    pid_ = -1;
}

// ======================= шлях до помічника =======================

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
