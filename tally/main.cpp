// tally/main.cpp — TallyService (Бекенд-2)
//
// Окремий процес-помічник. Сервер запускає його через fork + dup2 + exec так, що:
//   stdin  (fd 0) = кінець читання pipe «сервер -> помічник»  (команди),
//   stdout (fd 1) = кінець запису pipe «помічник -> сервер»   (відповіді),
//   stderr (fd 2) = діагностика (успадковується від сервера).
//
// Протокол (рядки з ';', кінець '\n'):
//   PROBE;<token>              -> ACK;<token>
//   IDEA;<idea_id>;<author>    -> ACK;<idea_id>
//   BALLOT;<client_id>;<ids>   -> (без відповіді)
//   TALLY                      -> RANK;<I3=3,I4=2,...>;<total_votes>  або  ERR;<reason>
//   END або EOF на stdin       -> процес завершується
//
// Запуск вручну для перевірки:
//   printf 'PROBE;x\nIDEA;I1;A\nBALLOT;A;I1\nTALLY\nEND\n' | ./tally

#include <algorithm>
#include <chrono>
#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <fstream>
#include <map>
#include <set>
#include <string>
#include <vector>

#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

namespace {

constexpr std::size_t kMaxLine = 4096;  // межа кадру разом із '\n'

// ---------- допоміжні функції ----------

// Ділить рядок по sep. Порожні поля зберігаються: "a;;b" -> {"a","","b"}.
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

// "I12" -> 12. Якщо формат не I<1..99> (без ведучих нулів) -> -1.
int parse_idea_number(const std::string& id) {
    if (id.size() < 2 || id.size() > 3 || id[0] != 'I') return -1;
    if (id[1] == '0') return -1;
    int n = 0;
    for (std::size_t i = 1; i < id.size(); ++i) {
        if (id[i] < '0' || id[i] > '9') return -1;
        n = n * 10 + (id[i] - '0');
    }
    return (n >= 1 && n <= 99) ? n : -1;
}

// Той самий формат, що й у журналі сервера (місцевий час із мілісекундами),
// інакше tests/tools/merge_journals.py неправильно впорядкує записи різних процесів.
std::string now_iso() {
    using namespace std::chrono;
    auto now = system_clock::now();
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

// Поле CSV у лапках (у результаті можуть бути коми: "I3=3,I4=2").
std::string csv_quote(const std::string& s) {
    std::string out = "\"";
    for (char c : s) {
        if (c == '"') out += '"';
        out += c;
    }
    out += '"';
    return out;
}

// Запис усього буфера у fd. write() може записати лише частину (n < розміру),
// тому йдемо циклом; EINTR (перервано сигналом) -> повторюємо.
// Повертає false, якщо запис неможливий (наприклад EPIPE: сервер закрив pipe).
bool write_all(int fd, const std::string& data) {
    std::size_t off = 0;
    while (off < data.size()) {
        ssize_t n = ::write(fd, data.data() + off, data.size() - off);
        if (n == -1) {
            if (errno == EINTR) continue;
            return false;
        }
        off += static_cast<std::size_t>(n);
    }
    return true;
}

// ---------- журнал logs/journal_tally_<pid>.csv ----------

class Journal {
public:
    void open(const std::string& dir) {
        if (mkdir(dir.c_str(), 0755) == -1 && errno != EEXIST) {
            int e = errno;
            std::fprintf(stderr, "tally: mkdir(%s) failed: %s\n", dir.c_str(), std::strerror(e));
            return;
        }
        std::string path = dir + "/journal_tally_" + std::to_string(getpid()) + ".csv";
        file_.open(path, std::ios::out | std::ios::app);
        if (!file_) {
            std::fprintf(stderr, "tally: cannot open journal %s\n", path.c_str());
            return;
        }
        file_ << "time_iso,pid,role,client_id,req_id_or_evt,op,result\n" << std::flush;
    }

    void log(const std::string& client, const std::string& evt,
             const std::string& op, const std::string& result) {
        if (!file_.is_open()) return;
        // flush після кожного рядка: якщо процес уб'ють (T6), журнал не втратиться
        file_ << now_iso() << ',' << getpid() << ",tally," << client << ','
              << evt << ',' << op << ',' << csv_quote(result) << '\n' << std::flush;
    }

private:
    std::ofstream file_;
};

// ---------- читання рядків зі stdin ----------
// pipe — потік байтів: один read() може дати півкоманди або кілька команд одразу.
// Тому накопичуємо буфер і ріжемо по '\n'.

class LineReader {
public:
    explicit LineReader(int fd) : fd_(fd) {}

    // true — є рядок (без '\n'); false — EOF або помилка.
    // too_long = true, якщо рядок перевищив kMaxLine (його вміст відкинуто).
    bool next(std::string& line, bool& too_long) {
        too_long = false;
        for (;;) {
            std::size_t pos = buf_.find('\n');
            if (pos != std::string::npos) {
                line = buf_.substr(0, pos);
                buf_.erase(0, pos + 1);
                if (skipping_) {  // це хвіст надто довгого рядка
                    skipping_ = false;
                    line.clear();
                    too_long = true;
                } else if (line.size() + 1 > kMaxLine) {
                    line.clear();
                    too_long = true;
                }
                return true;
            }
            if (buf_.size() >= kMaxLine) {  // '\n' так і не з'явився — кадр завеликий
                buf_.clear();
                skipping_ = true;
            }
            char tmp[1024];
            ssize_t n = ::read(fd_, tmp, sizeof tmp);
            if (n > 0) {
                buf_.append(tmp, static_cast<std::size_t>(n));
            } else if (n == 0) {
                return false;  // EOF: сервер закрив свій кінець запису
            } else {
                int e = errno;  // зберігаємо errno одразу
                if (e == EINTR) continue;
                failed_ = true;
                std::fprintf(stderr, "tally: read(stdin) failed: %s\n", std::strerror(e));
                return false;
            }
        }
    }

    bool failed() const { return failed_; }

private:
    int fd_;
    std::string buf_;
    bool skipping_ = false;
    bool failed_ = false;
};

// ---------- логіка підрахунку ----------

struct Idea {
    int num = 0;
    std::string id;
    std::string author;
    int votes = 0;
};

class TallyState {
public:
    TallyState(std::string out_path, Journal& journal)
        : out_path_(std::move(out_path)), journal_(journal) {}

    // Обробляє одну команду. Повертає рядок-відповідь (без '\n') або "" якщо відповіді немає.
    std::string handle(const std::string& line, bool& quit) {
        std::vector<std::string> f = split(line, ';');
        const std::string& cmd = f[0];
        if (cmd == "PROBE") return on_probe(f);
        if (cmd == "IDEA") return on_idea(f);
        if (cmd == "BALLOT") return on_ballot(f);
        if (cmd == "TALLY") return on_tally(f);
        if (cmd == "END") {
            journal_.log("-", "REQ", "END", "ok");
            quit = true;
            return "";
        }
        journal_.log("-", "REQ", cmd, "unknown_op");
        return "ERR;unknown_op";
    }

private:
    std::string on_probe(const std::vector<std::string>& f) {
        if (f.size() != 2 || f[1].empty()) {
            journal_.log("-", "REQ", "PROBE", "bad_probe");
            return "ERR;bad_probe";
        }
        journal_.log("-", "REQ", "PROBE", "ok");
        return "ACK;" + f[1];
    }

    std::string on_idea(const std::vector<std::string>& f) {
        int num = (f.size() == 3) ? parse_idea_number(f[1]) : -1;
        if (num < 0 || f[2].empty()) {
            journal_.log("-", "REQ", "IDEA", "bad_idea");
            return "ERR;bad_idea";
        }
        // Повторне IDEA з тим самим id не змінює нічого (операція ідемпотентна).
        if (ideas_.find(num) == ideas_.end()) {
            Idea idea;
            idea.num = num;
            idea.id = f[1];
            idea.author = f[2];
            ideas_[num] = idea;
        }
        journal_.log(f[2], "REQ", "IDEA", f[1]);
        return "ACK;" + f[1];
    }

    // BALLOT без відповіді, тому помилки лише в stderr і журнал.
    // Бюлетень клієнта ЗАМІНЮЄ попередній: так повторний TALLY не подвоює голоси.
    std::string on_ballot(const std::vector<std::string>& f) {
        if (f.size() != 3 || f[1].empty()) {
            std::fprintf(stderr, "tally: bad BALLOT frame\n");
            journal_.log("-", "REQ", "BALLOT", "bad_frame");
            return "";
        }
        std::set<int> nums;
        if (!f[2].empty()) {
            for (const std::string& id : split(f[2], ',')) {
                int num = parse_idea_number(id);
                if (num < 0) {
                    std::fprintf(stderr, "tally: bad idea id '%s' in BALLOT from %s\n",
                                 id.c_str(), f[1].c_str());
                    journal_.log(f[1], "REQ", "BALLOT", "bad_idea_id");
                    return "";
                }
                nums.insert(num);
            }
        }
        ballots_[f[1]] = nums;
        journal_.log(f[1], "REQ", "BALLOT", f[2]);
        return "";
    }

    std::string on_tally(const std::vector<std::string>& f) {
        if (f.size() != 1) {
            journal_.log("-", "REQ", "TALLY", "bad_tally");
            return "ERR;bad_tally";
        }
        // 1) порахувати голоси з нуля
        for (auto& kv : ideas_) kv.second.votes = 0;
        int total = 0;
        for (const auto& b : ballots_) {
            for (int num : b.second) {
                auto it = ideas_.find(num);
                if (it == ideas_.end()) {
                    std::fprintf(stderr, "tally: vote from %s for unknown idea %d ignored\n",
                                 b.first.c_str(), num);
                    continue;
                }
                ++it->second.votes;
                ++total;
            }
        }
        // 2) сортування: голоси за спаданням, при рівності — числовий ID за зростанням
        std::vector<const Idea*> sorted;
        for (const auto& kv : ideas_) sorted.push_back(&kv.second);
        std::sort(sorted.begin(), sorted.end(), [](const Idea* a, const Idea* b) {
            if (a->votes != b->votes) return a->votes > b->votes;
            return a->num < b->num;
        });
        // 3) файл і відповідь
        std::string err;
        if (!write_csv(sorted, total, err)) {
            journal_.log("-", "REQ", "TALLY", err);
            return "ERR;" + err;
        }
        std::string ranking;
        for (const Idea* i : sorted) {
            if (!ranking.empty()) ranking += ',';
            ranking += i->id + "=" + std::to_string(i->votes);
        }
        journal_.log("-", "REQ", "TALLY", ranking + " total=" + std::to_string(total));
        return "RANK;" + ranking + ";" + std::to_string(total);
    }

    // Атомарний запис: пишемо у <файл>.tmp, потім rename() (на одній ФС — атомарний).
    // Той, хто читає ranking.csv, ніколи не побачить напівзаписаний файл.
    bool write_csv(const std::vector<const Idea*>& sorted, int total, std::string& err) {
        const std::string tmp = out_path_ + ".tmp";
        {
            std::ofstream f(tmp, std::ios::out | std::ios::trunc);
            if (!f) {
                err = "csv_open_failed";
                return false;
            }
            f << "rank,idea_id,author,votes\n";
            int rank = 1;
            for (const Idea* i : sorted) {
                f << rank++ << ',' << i->id << ',' << i->author << ',' << i->votes << '\n';
            }
            f << "total_votes," << total << '\n';
            f << "top3,";
            for (std::size_t k = 0; k < sorted.size() && k < 3; ++k) {
                if (k > 0) f << ' ';
                f << sorted[k]->id;
            }
            f << '\n';
            f.close();
            if (f.fail()) {
                err = "csv_write_failed";
                unlink(tmp.c_str());
                return false;
            }
        }
        if (rename(tmp.c_str(), out_path_.c_str()) == -1) {
            int e = errno;
            std::fprintf(stderr, "tally: rename failed: %s\n", std::strerror(e));
            unlink(tmp.c_str());
            err = "csv_rename_failed";
            return false;
        }
        return true;
    }

    std::string out_path_;
    Journal& journal_;
    std::map<int, Idea> ideas_;                   // ключ — числовий ID
    std::map<std::string, std::set<int>> ballots_;  // client_id -> ID ідей
};

}  // namespace

int main(int argc, char** argv) {
    std::string out_path = "ranking.csv";
    std::string log_dir = "logs";
    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        if (a == "--out" && i + 1 < argc) {
            out_path = argv[++i];
        } else if (a == "--log-dir" && i + 1 < argc) {
            log_dir = argv[++i];
        } else {
            std::fprintf(stderr, "usage: tally [--out file] [--log-dir dir]\n");
            return 2;
        }
    }

    // Якщо сервер помре, запис у stdout дасть EPIPE, а не вб'є процес сигналом.
    signal(SIGPIPE, SIG_IGN);
    // Ctrl+C у терміналі надсилає SIGINT усій групі процесів, разом із помічником.
    // Завершенням помічника керує сервер (END або EOF на stdin), тому SIGINT ігноруємо.
    signal(SIGINT, SIG_IGN);

    Journal journal;
    journal.open(log_dir);
    journal.log("-", "START", "-", "pid=" + std::to_string(getpid()));

    TallyState state(out_path, journal);
    LineReader reader(STDIN_FILENO);
    std::string line;
    bool too_long = false;
    bool quit = false;

    while (!quit && reader.next(line, too_long)) {
        std::string reply;
        if (too_long) {
            reply = "ERR;line_too_long";
        } else {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            reply = state.handle(line, quit);
        }
        // write() іде напряму в pipe без буфера в користувацькому просторі,
        // тому окремий flush не потрібен: відповідь одразу доступна серверу.
        if (!reply.empty() && !write_all(STDOUT_FILENO, reply + "\n")) {
            journal.log("-", "STOP", "-", "stdout_closed");
            return 1;
        }
    }

    journal.log("-", "STOP", "-", quit ? "END" : (reader.failed() ? "read_error" : "EOF"));
    return 0;
}
