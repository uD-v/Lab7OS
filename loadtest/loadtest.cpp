// loadtest — тестовий клієнт для навантажувального досліду T7 (IdeaBoard, ЛР №7).
//
// Що робить:
//   1. Запускає N потоків. Кожен потік відкриває ВЛАСНЕ TCP-з'єднання з сервером
//      (127.0.0.1:<port>) під ID L1…LN і виконує HELLO.
//   2. Бар'єр: коли всі N потоків підключилися, головний потік фіксує момент старту
//      (steady_clock) і дозволяє всім почати.
//   3. Кожен потік надсилає <count> запитів PROBE з унікальними токенами ПОСЛІДОВНО:
//      наступний — лише після повної відповіді на попередній. Для кожного запиту
//      міряється RTT (від send до отримання повного рядка відповіді).
//   4. Коли всі потоки закінчили — головний потік фіксує кінець серії і (якщо задано
//      --server-pid) читає CPU і RSS сервера з /proc ДО того, як клієнти надішлють QUIT.
//   5. Підсумок: S, E, T, середній RTT (тільки успішні), S/T, ΔCPU, RSS, CPU%.
//      Рядок дописується в CSV (за замовчуванням tests/t7/results.csv).
//
// HELLO і QUIT у час серії та в RTT НЕ входять.
//
// Збирання:  g++ -std=c++17 -O2 -Wall -Wextra -pthread loadtest.cpp -o loadtest
// Запуск:    ./loadtest --port 50707 --clients 10 --count 50 --server-pid 12345

#include <arpa/inet.h>    // inet_pton, htons
#include <netinet/in.h>   // sockaddr_in
#include <poll.h>         // poll
#include <sys/socket.h>   // socket, connect, send, recv
#include <unistd.h>       // close, sysconf

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

using Clock = std::chrono::steady_clock;  // монотонний: не стрибає при зміні системного часу

// ---------------------------------------------------------------- параметри
struct Options {
    int port = 50707;
    int clients = 1;
    int count = 50;
    int server_pid = 0;          // 0 = не вимірювати CPU/RSS
    int timeout_ms = 10000;      // тайм-аут одного запиту (методичка: до 10 с для PROBE)
    std::string out = "tests/t7/results.csv";
    std::string rtt_out;         // необов'язково: RTT кожного запиту
    std::string label;           // мітка серії, напр. "rep1"
};

static void usage() {
    std::cerr << "Використання: loadtest --port P --clients N [--count 50] [--server-pid PID]\n"
                 "                [--timeout-ms 10000] [--out tests/t7/results.csv]\n"
                 "                [--rtt-out файл.csv] [--label мітка]\n";
}

static bool parse_args(int argc, char** argv, Options& o) {
    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        if (i + 1 >= argc) { usage(); return false; }
        std::string v = argv[++i];
        try {
            if (a == "--port") o.port = std::stoi(v);
            else if (a == "--clients") o.clients = std::stoi(v);
            else if (a == "--count") o.count = std::stoi(v);
            else if (a == "--server-pid") o.server_pid = std::stoi(v);
            else if (a == "--timeout-ms") o.timeout_ms = std::stoi(v);
            else if (a == "--out") o.out = v;
            else if (a == "--rtt-out") o.rtt_out = v;
            else if (a == "--label") o.label = v;
            else { usage(); return false; }
        } catch (...) { usage(); return false; }
    }
    if (o.clients < 1 || o.clients > 10 || o.count < 1 || o.port < 1 || o.port > 65535) {
        std::cerr << "Помилка: clients 1..10, count >= 1, port 1..65535\n";
        return false;
    }
    return true;
}

// ---------------------------------------------------------------- мережа
// connect_local: socket() + connect() на 127.0.0.1:port. Повертає fd або -1.
static int connect_local(int port, std::string& err) {
    // socket(AF_INET, SOCK_STREAM, 0) — TCP-сокет IPv4; повертає fd >= 0 або -1 і errno.
    int fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) { err = std::string("socket: ") + std::strerror(errno); return -1; }

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(static_cast<uint16_t>(port));   // порт у мережевому порядку байтів
    if (inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr) != 1) {
        err = "inet_pton"; close(fd); return -1;
    }
    // connect() — 0 при успіху, -1 при помилці (ECONNREFUSED, якщо сервер не слухає).
    while (connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) < 0) {
        if (errno == EINTR) continue;
        err = std::string("connect: ") + std::strerror(errno);
        close(fd);
        return -1;
    }
    return fd;
}

// send_all: send() може записати лише частину байтів — повторюємо до кінця.
// MSG_NOSIGNAL: якщо сервер закрив з'єднання, отримаємо EPIPE замість сигналу SIGPIPE.
static bool send_all(int fd, const std::string& data) {
    const char* p = data.data();
    size_t left = data.size();
    while (left > 0) {
        ssize_t n = send(fd, p, left, MSG_NOSIGNAL);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return false;
        p += n;
        left -= static_cast<size_t>(n);
    }
    return true;
}

// LineReader: TCP — потік байтів, тому накопичуємо буфер і ріжемо по '\n'.
enum class ReadStatus { Ok, Timeout, Closed, Error, TooLong };

class LineReader {
public:
    explicit LineReader(int fd) : fd_(fd) {}

    // Прочитати один повний рядок (без '\n' і '\r'), чекаючи не довше deadline.
    ReadStatus read_line(std::string& line, Clock::time_point deadline) {
        for (;;) {
            size_t pos = buf_.find('\n');
            if (pos != std::string::npos) {
                line = buf_.substr(0, pos);
                buf_.erase(0, pos + 1);
                if (!line.empty() && line.back() == '\r') line.pop_back();
                return ReadStatus::Ok;
            }
            if (buf_.size() > kMaxFrame) return ReadStatus::TooLong;

            auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - Clock::now()).count();
            if (left <= 0) return ReadStatus::Timeout;

            // poll() чекає, доки в сокеті з'являться дані, але не довше left мс.
            // Повертає >0 — готово, 0 — тайм-аут, -1 — помилка.
            pollfd pfd{fd_, POLLIN, 0};
            int pr = poll(&pfd, 1, static_cast<int>(left));
            if (pr < 0) { if (errno == EINTR) continue; return ReadStatus::Error; }
            if (pr == 0) return ReadStatus::Timeout;

            char tmp[4096];
            // recv(): >0 — прочитано байтів, 0 — сервер закрив з'єднання, -1 — помилка.
            ssize_t n = recv(fd_, tmp, sizeof(tmp), 0);
            if (n < 0) { if (errno == EINTR) continue; return ReadStatus::Error; }
            if (n == 0) return ReadStatus::Closed;
            buf_.append(tmp, static_cast<size_t>(n));
        }
    }

private:
    static constexpr size_t kMaxFrame = 4096;  // відповідь чи подія ≤ 4096 байтів
    int fd_;
    std::string buf_;
};

static std::vector<std::string> split(const std::string& s, char sep) {
    std::vector<std::string> out;
    std::string cur;
    for (char c : s) {
        if (c == sep) { out.push_back(cur); cur.clear(); }
        else cur += c;
    }
    out.push_back(cur);
    return out;
}

// Чекаємо RES з потрібним request_id. Рядки EVT;... та чужі RES пропускаємо.
// Повертає Ok і поля відповіді (RES;id;OK;...) або статус помилки.
static ReadStatus wait_response(LineReader& rd, int req_id, Clock::time_point deadline,
                                std::vector<std::string>& fields) {
    const std::string want = std::to_string(req_id);
    std::string line;
    for (;;) {
        ReadStatus st = rd.read_line(line, deadline);
        if (st != ReadStatus::Ok) return st;
        fields = split(line, ';');
        if (fields.size() >= 3 && fields[0] == "RES" && fields[1] == want) return ReadStatus::Ok;
        // інакше — EVT або запізніла відповідь на попередній запит: ігноруємо
    }
}

// ---------------------------------------------------------------- бар'єр
// Простий бар'єр на mutex + condition_variable (без sleep):
//   arrive()       — потік підключився (або не зміг) і чекає на старт;
//   finish()       — потік завершив серію PROBE і чекає дозволу на QUIT.
class Gate {
public:
    explicit Gate(int n) : n_(n) {}

    Clock::time_point arrive_and_wait_start() {
        std::unique_lock<std::mutex> lk(m_);
        ++arrived_;
        cv_.notify_all();
        cv_.wait(lk, [&] { return started_; });
        return start_;
    }
    void wait_all_arrived() {
        std::unique_lock<std::mutex> lk(m_);
        cv_.wait(lk, [&] { return arrived_ == n_; });
    }
    void start(Clock::time_point t) {
        { std::lock_guard<std::mutex> lk(m_); start_ = t; started_ = true; }
        cv_.notify_all();
    }
    void finish_and_wait_quit() {
        std::unique_lock<std::mutex> lk(m_);
        ++finished_;
        cv_.notify_all();
        cv_.wait(lk, [&] { return quit_allowed_; });
    }
    void wait_all_finished() {
        std::unique_lock<std::mutex> lk(m_);
        cv_.wait(lk, [&] { return finished_ == n_; });
    }
    void allow_quit() {
        { std::lock_guard<std::mutex> lk(m_); quit_allowed_ = true; }
        cv_.notify_all();
    }

private:
    std::mutex m_;
    std::condition_variable cv_;
    int n_;
    int arrived_ = 0, finished_ = 0;
    bool started_ = false, quit_allowed_ = false;
    Clock::time_point start_;
};

// ---------------------------------------------------------------- робота потоку
struct Sample { int seq; double rtt_ms; bool ok; };

struct ClientResult {
    std::string id;
    int ok = 0, err = 0;
    std::vector<Sample> samples;
    Clock::time_point finish;
    std::string note;  // текст першої помилки
};

static void client_thread(const Options& o, int index, Gate& gate, ClientResult& r) {
    r.id = "L" + std::to_string(index);
    std::string err;
    int fd = connect_local(o.port, err);
    bool ready = false;
    int req_id = 1;

    if (fd >= 0) {
        LineReader rd(fd);
        std::vector<std::string> f;
        auto dl = Clock::now() + std::chrono::milliseconds(o.timeout_ms);
        if (send_all(fd, "REQ;1;" + r.id + ";HELLO\n") &&
            wait_response(rd, 1, dl, f) == ReadStatus::Ok && f[2] == "OK") {
            ready = true;
        } else {
            err = "HELLO не вдався" + (f.size() >= 4 ? " (" + f[3] + ")" : std::string());
        }

        Clock::time_point start = gate.arrive_and_wait_start();  // ---- бар'єр старту
        (void)start;

        if (ready) {
            for (int k = 1; k <= o.count; ++k) {
                ++req_id;
                std::string token = r.id + "-" + std::to_string(k);
                std::string msg = "REQ;" + std::to_string(req_id) + ";" + r.id + ";PROBE;" + token + "\n";

                auto t0 = Clock::now();
                bool ok = false;
                ReadStatus st = ReadStatus::Error;
                if (send_all(fd, msg)) {
                    st = wait_response(rd, req_id, t0 + std::chrono::milliseconds(o.timeout_ms), f);
                    // Успіх — лише RES;id;OK;<той самий токен>
                    ok = (st == ReadStatus::Ok && f.size() >= 4 && f[2] == "OK" && f[3] == token);
                }
                auto t1 = Clock::now();
                double rtt = std::chrono::duration<double, std::milli>(t1 - t0).count();
                r.samples.push_back({k, rtt, ok});
                if (ok) { ++r.ok; continue; }

                ++r.err;
                if (r.note.empty()) {
                    if (st == ReadStatus::Timeout) r.note = "тайм-аут";
                    else if (st == ReadStatus::Ok) r.note = "відповідь " + f[2] + (f.size() >= 4 ? ";" + f[3] : "");
                    else r.note = "з'єднання втрачено";
                }
                // Якщо з'єднання зламане — решту запитів зараховуємо як помилки.
                if (st == ReadStatus::Closed || st == ReadStatus::Error || st == ReadStatus::TooLong) {
                    r.err += o.count - k;
                    break;
                }
            }
        } else {
            r.err = o.count;
        }
        r.finish = Clock::now();
        gate.finish_and_wait_quit();  // ---- чекаємо, поки головний потік зніме CPU/RSS

        if (ready) {
            ++req_id;
            if (send_all(fd, "REQ;" + std::to_string(req_id) + ";" + r.id + ";QUIT\n"))
                wait_response(rd, req_id, Clock::now() + std::chrono::seconds(2), f);
        }
        close(fd);
    } else {
        // Не підключилися: все одно проходимо бар'єри, щоб не заблокувати інших.
        gate.arrive_and_wait_start();
        r.err = o.count;
        r.finish = Clock::now();
        gate.finish_and_wait_quit();
    }
    if (!err.empty() && r.note.empty()) r.note = err;
}

// ---------------------------------------------------------------- /proc
// /proc/<pid>/stat: поля 14 (utime) і 15 (stime) — час CPU у тактах (clock ticks).
// Ім'я процесу (поле 2) у дужках і може містити пробіли, тож шукаємо останню ')'.
static bool read_cpu_ms(int pid, double& ms) {
    std::ifstream f("/proc/" + std::to_string(pid) + "/stat");
    std::string s;
    if (!std::getline(f, s)) return false;
    size_t p = s.rfind(')');
    if (p == std::string::npos) return false;
    std::istringstream is(s.substr(p + 2));  // починається з поля 3 (state)
    std::string skip;
    for (int i = 3; i < 14; ++i) is >> skip;  // поля 3..13
    unsigned long long ut = 0, st = 0;
    if (!(is >> ut >> st)) return false;
    long hz = sysconf(_SC_CLK_TCK);           // тактів за секунду (зазвичай 100)
    if (hz <= 0) return false;
    ms = static_cast<double>(ut + st) * 1000.0 / static_cast<double>(hz);
    return true;
}

// /proc/<pid>/status: рядок "VmRSS:   12345 kB" — резидентна пам'ять.
static bool read_rss_kb(int pid, long& kb) {
    std::ifstream f("/proc/" + std::to_string(pid) + "/status");
    std::string line;
    while (std::getline(f, line)) {
        if (line.rfind("VmRSS:", 0) == 0) {
            std::istringstream is(line.substr(6));
            return static_cast<bool>(is >> kb);
        }
    }
    return false;
}

static std::string now_iso() {
    std::time_t t = std::time(nullptr);
    std::tm tm{};
    localtime_r(&t, &tm);
    char buf[32];
    std::strftime(buf, sizeof(buf), "%Y-%m-%dT%H:%M:%S", &tm);
    return buf;
}

// ---------------------------------------------------------------- main
int main(int argc, char** argv) {
    Options o;
    if (!parse_args(argc, argv, o)) return 2;

    Gate gate(o.clients);
    std::vector<ClientResult> results(static_cast<size_t>(o.clients));
    std::vector<std::thread> threads;
    for (int i = 0; i < o.clients; ++i)
        threads.emplace_back(client_thread, std::cref(o), i + 1, std::ref(gate), std::ref(results[static_cast<size_t>(i)]));

    gate.wait_all_arrived();                       // усі N підключилися (або відмовили)
    double cpu0 = 0, cpu1 = 0;
    long rss = -1;
    bool have_cpu = o.server_pid > 0 && read_cpu_ms(o.server_pid, cpu0);
    if (o.server_pid > 0 && !have_cpu)
        std::cerr << "Увага: не вдалося прочитати /proc/" << o.server_pid << "/stat\n";

    const Clock::time_point start = Clock::now();  // ---- початок серії
    gate.start(start);
    gate.wait_all_finished();                      // усі надіслали свої PROBE

    if (have_cpu && !read_cpu_ms(o.server_pid, cpu1)) have_cpu = false;
    if (o.server_pid > 0 && !read_rss_kb(o.server_pid, rss)) rss = -1;  // RSS — до QUIT
    gate.allow_quit();
    for (auto& t : threads) t.join();

    // ---- підсумок
    int S = 0, E = 0;
    double rtt_sum = 0, rtt_min = 1e18, rtt_max = 0;
    Clock::time_point last = start;
    for (const auto& r : results) {
        S += r.ok;
        E += r.err;
        last = std::max(last, r.finish);
        for (const auto& s : r.samples) {
            if (!s.ok) continue;                   // середній RTT — лише з успішних
            rtt_sum += s.rtt_ms;
            rtt_min = std::min(rtt_min, s.rtt_ms);
            rtt_max = std::max(rtt_max, s.rtt_ms);
        }
    }
    double T = std::chrono::duration<double>(last - start).count();  // секунди
    double rtt_avg = S > 0 ? rtt_sum / S : 0;
    if (S == 0) rtt_min = 0;
    double thr = T > 0 ? S / T : 0;
    double dcpu = have_cpu ? cpu1 - cpu0 : -1;
    double cpu_pct = (have_cpu && T > 0) ? 100.0 * dcpu / (T * 1000.0) : -1;

    std::cout << std::fixed << std::setprecision(3)
              << "N=" << o.clients << " count=" << o.count << "\n"
              << "S/E      = " << S << "/" << E << "  (очікується S+E = " << o.clients * o.count << ")\n"
              << "T        = " << T << " с\n"
              << "RTT сер. = " << rtt_avg << " мс (min " << rtt_min << ", max " << rtt_max << ")\n"
              << "S/T      = " << thr << " зап./с\n";
    if (have_cpu) std::cout << "CPU      = " << dcpu << " мс, CPU% = " << cpu_pct << "\n";
    if (rss >= 0) std::cout << "RAM      = " << rss << " КБ (VmRSS)\n";
    for (const auto& r : results)
        if (!r.note.empty()) std::cout << "  " << r.id << ": " << r.err << " помилок, перша: " << r.note << "\n";

    // ---- CSV
    namespace fs = std::filesystem;
    std::error_code ec;
    fs::path out(o.out);
    if (out.has_parent_path()) fs::create_directories(out.parent_path(), ec);
    bool new_file = !fs::exists(out, ec);
    std::ofstream csv(o.out, std::ios::app);
    if (!csv) { std::cerr << "Не вдалося відкрити " << o.out << "\n"; return 1; }
    if (new_file)
        csv << "time,label,N,count,S,E,T_s,rtt_avg_ms,rtt_min_ms,rtt_max_ms,throughput_rps,cpu_ms,rss_kb,cpu_pct\n";
    csv << std::fixed << std::setprecision(3)
        << now_iso() << "," << o.label << "," << o.clients << "," << o.count << ","
        << S << "," << E << "," << T << "," << rtt_avg << "," << rtt_min << "," << rtt_max << ","
        << thr << "," << dcpu << "," << rss << "," << cpu_pct << "\n";
    std::cout << "Дописано в " << o.out << "\n";

    if (!o.rtt_out.empty()) {
        std::ofstream rf(o.rtt_out);
        rf << "client,seq,rtt_ms,ok\n" << std::fixed << std::setprecision(3);
        for (const auto& r : results)
            for (const auto& s : r.samples) rf << r.id << "," << s.seq << "," << s.rtt_ms << "," << (s.ok ? 1 : 0) << "\n";
    }
    return (E == 0) ? 0 : 1;
}
