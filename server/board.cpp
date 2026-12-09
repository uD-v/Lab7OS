#include "board.h"

#include <algorithm>

#include "protocol.h"

namespace {

constexpr std::size_t kMaxIdeas = 20;
constexpr std::size_t kMaxTextChars = 80;
constexpr std::size_t kMaxTextBytes = 160;  // щоб LIST із 20 ідей вмістився у 4096 байтів
constexpr std::size_t kMaxVotes = 3;

Outcome err(const std::string& code) { return Outcome{false, code, {}}; }

// Ціле число з рядка, що містить лише цифри, у діапазоні [lo, hi].
bool parse_int(const std::string& s, long long lo, long long hi, long long& out) {
    if (s.empty() || s.size() > 9) return false;
    for (char c : s)
        if (c < '0' || c > '9') return false;
    out = std::stoll(s);
    return out >= lo && out <= hi;
}

// ID ідеї: "I1"…"I99", без провідних нулів.
bool valid_idea_id(const std::string& s) {
    if (s.size() < 2 || s.size() > 3 || s[0] != 'I' || s[1] == '0') return false;
    long long n;
    return parse_int(s.substr(1), 1, 99, n);
}

// Кількість символів UTF-8: рахуємо байти, які не є продовженням символу (10xxxxxx).
std::size_t utf8_len(const std::string& s) {
    std::size_t n = 0;
    for (unsigned char c : s)
        if ((c & 0xC0) != 0x80) ++n;
    return n;
}

const char* phase_name(Phase p) {
    switch (p) {
        case Phase::Idle: return "IDLE";
        case Phase::Ideas: return "IDEAS";
        case Phase::Voting: return "VOTING";
        case Phase::Closed: return "CLOSED";
    }
    return "?";
}

}  // namespace

// ---------------------------------------------------------------------
// Перехід фаз. Викликається і потоком таймера, і КОЖНОЮ командою.
// Так VOTE, що прийшов одразу після дедлайну, отримає BAD_STATE, навіть
// якщо потік таймера ще не встиг прокинутися. Оскільки все відбувається
// під mu_, кожен перехід виконується рівно один раз: хто перший — той і
// переводить фазу та отримує подію для розсилки.
// ---------------------------------------------------------------------
void Board::advance_locked(Clock::time_point now, std::vector<Event>& events) {
    while ((phase_ == Phase::Ideas || phase_ == Phase::Voting) && now >= deadline_) {
        if (phase_ == Phase::Ideas) {
            phase_ = Phase::Voting;
            deadline_ += vote_dur_;  // відлік від дедлайну, а не від "now"
            events.push_back({"EVT;PHASE;VOTING;" + std::to_string(remaining_ms_locked(now)), ""});
        } else {
            phase_ = Phase::Closed;
            events.push_back({"EVT;PHASE;CLOSED;0", ""});
            cv_.notify_all();  // розбудити таймер: він запустить підрахунок
        }
    }
}

long long Board::remaining_ms_locked(Clock::time_point now) const {
    if (phase_ != Phase::Ideas && phase_ != Phase::Voting) return 0;
    auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline_ - now).count();
    return left > 0 ? left : 0;
}

std::vector<Ballot> Board::ballots_locked() const {
    std::vector<Ballot> out;
    for (const auto& kv : votes_) {
        if (kv.second.empty()) continue;
        out.push_back({kv.first, std::vector<std::string>(kv.second.begin(), kv.second.end())});
    }
    return out;
}

// ---------------------------------------------------------------------
// Команди
// ---------------------------------------------------------------------
Outcome Board::hello_info() {
    std::lock_guard<std::mutex> lk(mu_);
    auto now = Clock::now();
    Outcome out;
    advance_locked(now, out.events);
    out.data = std::string(phase_name(phase_)) + ";" + std::to_string(remaining_ms_locked(now));
    return out;
}

Outcome Board::start(const std::string& client, const std::vector<std::string>& args) {
    long long ideas_ms = 0, vote_ms = 0;
    if (args.size() != 2 || !parse_int(args[0], 5000, 60000, ideas_ms) ||
        !parse_int(args[1], 5000, 60000, vote_ms))
        return err("BAD_REQUEST");
    if (client != "A") return err("CONFLICT");  // сеанс починає лише A

    std::lock_guard<std::mutex> lk(mu_);
    auto now = Clock::now();
    Outcome out;
    advance_locked(now, out.events);
    if (phase_ != Phase::Idle) {
        out.ok = false;
        out.data = "BAD_STATE";
        return out;
    }
    phase_ = Phase::Ideas;
    deadline_ = now + std::chrono::milliseconds(ideas_ms);
    vote_dur_ = std::chrono::milliseconds(vote_ms);
    out.events.push_back({"EVT;PHASE;IDEAS;" + std::to_string(ideas_ms), ""});
    cv_.notify_all();  // таймер чекав без дедлайну — тепер дедлайн з'явився
    return out;
}

Outcome Board::add_begin(const std::string& client, const std::vector<std::string>& args,
                         std::string& idea_id_out) {
    if (args.size() != 2) return err("BAD_REQUEST");
    const std::string& id = args[0];
    const std::string& text = args[1];
    if (!valid_idea_id(id) || text.empty() || utf8_len(text) > kMaxTextChars ||
        text.size() > kMaxTextBytes || text.find_first_of(",|") != std::string::npos)
        return err("BAD_REQUEST");

    std::lock_guard<std::mutex> lk(mu_);
    Outcome out;
    advance_locked(Clock::now(), out.events);
    if (phase_ != Phase::Ideas)
        out = Outcome{false, "BAD_STATE", std::move(out.events)};
    else if (ideas_.count(id))
        out = Outcome{false, "DUPLICATE", std::move(out.events)};
    else if (ideas_.size() >= kMaxIdeas)
        out = Outcome{false, "BUSY", std::move(out.events)};
    else {
        ideas_[id] = Idea{client, text, false};  // резерв: інший клієнт уже не займе цей ID
        order_.push_back(id);
        idea_id_out = id;
    }
    return out;
}

Outcome Board::add_commit(const std::string& idea_id) {
    std::lock_guard<std::mutex> lk(mu_);
    Outcome out;
    auto it = ideas_.find(idea_id);
    if (it == ideas_.end()) return err("NOT_FOUND");  // не мало б статися
    it->second.visible = true;
    // Нова ідея — подія для всіх, крім автора (він отримає RES OK).
    out.events.push_back(
        {"EVT;IDEA;" + idea_id + ";" + it->second.author + ";" + it->second.text, it->second.author});
    return out;
}

void Board::add_rollback(const std::string& idea_id) {
    std::lock_guard<std::mutex> lk(mu_);
    ideas_.erase(idea_id);
    order_.erase(std::remove(order_.begin(), order_.end(), idea_id), order_.end());
}

Outcome Board::vote(const std::string& client, const std::vector<std::string>& args) {
    if (args.size() != 1 || !valid_idea_id(args[0])) return err("BAD_REQUEST");
    const std::string& id = args[0];

    std::lock_guard<std::mutex> lk(mu_);
    Outcome out;
    advance_locked(Clock::now(), out.events);
    auto fail = [&](const char* code) {
        out.ok = false;
        out.data = code;
        return out;
    };
    if (phase_ != Phase::Voting) return fail("BAD_STATE");
    auto it = ideas_.find(id);
    if (it == ideas_.end() || !it->second.visible) return fail("NOT_FOUND");

    // Голоси зберігаються за client_id, тож перепідключення ліміт не скидає.
    auto& mine = votes_[client];
    if (mine.count(id)) return fail("DUPLICATE");      // вже голосував за цю ідею
    if (mine.size() >= kMaxVotes) return fail("CONFLICT");  // ліміт 3 голоси
    mine.insert(id);
    out.data = std::to_string(mine.size()) + "/" + std::to_string(kMaxVotes);
    return out;
}

Outcome Board::list() {
    std::lock_guard<std::mutex> lk(mu_);
    auto now = Clock::now();
    Outcome out;
    advance_locked(now, out.events);
    std::vector<std::string> items;
    for (const auto& id : order_) {
        const Idea& idea = ideas_.at(id);
        if (idea.visible) items.push_back(id + "|" + idea.author + "|" + idea.text);
    }
    out.data = std::string(phase_name(phase_)) + ";" + std::to_string(remaining_ms_locked(now)) +
               ";" + join(items, ',');
    return out;
}

Outcome Board::results() {
    std::lock_guard<std::mutex> lk(mu_);
    Outcome out;
    advance_locked(Clock::now(), out.events);
    if (phase_ != Phase::Closed) {
        out.ok = false;
        out.data = "BAD_STATE";
    } else if (results_failed_) {
        out.ok = false;
        out.data = "HELPER_ERROR";
    } else if (!results_ready_) {
        out.ok = false;
        out.data = "BAD_STATE";  // підрахунок ще триває
    } else {
        out.data = results_;
    }
    return out;
}

// ---------------------------------------------------------------------
// Потік таймера фаз
// ---------------------------------------------------------------------
void Board::run_timer(HelperLink& helper,
                      const std::function<void(const std::vector<Event>&)>& publish,
                      Journal& journal) {
    std::unique_lock<std::mutex> lk(mu_);
    while (!stop_) {
        if (phase_ == Phase::Ideas || phase_ == Phase::Voting)
            cv_.wait_until(lk, deadline_);  // спимо до дедлайну (або до notify)
        else if (!(phase_ == Phase::Closed && !tally_started_))
            cv_.wait(lk);  // IDLE або вже пораховано — чекаємо START чи stop()
        if (stop_) break;

        std::vector<Event> events;
        advance_locked(Clock::now(), events);

        bool need_tally = (phase_ == Phase::Closed && !tally_started_);
        std::vector<Ballot> ballots;
        if (need_tally) {
            tally_started_ = true;
            ballots = ballots_locked();  // знімок під mutex
        }

        lk.unlock();  // далі — розсилка й обмін із помічником, лише без mutex!
        if (!events.empty()) publish(events);

        if (need_tally) {
            journal.log("-", "-", "TALLY", "send " + std::to_string(ballots.size()) + " ballots");
            auto rank = helper.tally(ballots);  // до 10 с, mutex не утримується

            std::vector<Event> done;
            lk.lock();
            // Очікуваний формат: "I3=3,I4=2,I1=1,I2=1;7"
            std::vector<std::string> parts = rank ? split(*rank, ';') : std::vector<std::string>{};
            if (parts.size() == 2) {
                std::vector<std::string> top;
                if (!parts[0].empty())
                    for (const auto& item : split(parts[0], ',')) {
                        if (top.size() == 3) break;
                        top.push_back(item.substr(0, item.find('=')));
                    }
                results_ = parts[0] + ";" + join(top, ',');
                results_ready_ = true;
                done.push_back({"EVT;RESULT_READY", ""});
            } else {
                results_failed_ = true;
            }
            std::string summary = results_ready_ ? "OK " + results_ + " total=" + parts[1] : "HELPER_ERROR";
            lk.unlock();

            journal.log("-", "-", "TALLY", summary);
            if (!done.empty()) publish(done);
        }
        lk.lock();
    }
}

void Board::stop() {
    std::lock_guard<std::mutex> lk(mu_);
    stop_ = true;
    cv_.notify_all();
}
