// =====================================================================
//  ТИМЧАСОВА ЗАГЛУШКА. ЦЕ НЕ IPC!
//  Потрібна лише для того, щоб Бекенд-1 міг тестувати сервер до того,
//  як Бекенд-2 напише справжній helper_link.cpp (pipe + fork + exec).
//  Рахує рейтинг усередині процесу сервера, тому з нею НЕ проходять T1 і T6,
//  а лабу з нею не приймуть. Після появи helper_link.cpp — видалити
//  цей файл і замінити його в CMakeLists.txt.
// =====================================================================
#include "helper_link.h"

#include <algorithm>
#include <map>
#include <mutex>
#include <unistd.h>

struct HelperLink::Impl {
    std::mutex mu;
    std::map<std::string, std::string> ideas;  // id -> автор
    bool running = false;
};

HelperLink::HelperLink() : impl_(new Impl) {}
HelperLink::~HelperLink() = default;

bool HelperLink::start(const std::string&) {
    std::lock_guard<std::mutex> lk(impl_->mu);
    impl_->running = true;
    return true;
}

bool HelperLink::probe(const std::string&) {
    std::lock_guard<std::mutex> lk(impl_->mu);
    return impl_->running;
}

bool HelperLink::add_idea(const std::string& idea_id, const std::string& author) {
    std::lock_guard<std::mutex> lk(impl_->mu);
    if (!impl_->running) return false;
    impl_->ideas[idea_id] = author;
    return true;
}

std::optional<std::string> HelperLink::tally(const std::vector<Ballot>& ballots) {
    std::lock_guard<std::mutex> lk(impl_->mu);
    if (!impl_->running) return std::nullopt;

    std::map<std::string, int> votes;
    for (const auto& kv : impl_->ideas) votes[kv.first] = 0;
    int total = 0;
    for (const auto& b : ballots)
        for (const auto& id : b.idea_ids) {
            ++votes[id];
            ++total;
        }

    std::vector<std::pair<std::string, int>> rank(votes.begin(), votes.end());
    auto num = [](const std::string& id) { return std::stoi(id.substr(1)); };
    std::sort(rank.begin(), rank.end(), [&](const auto& a, const auto& b) {
        if (a.second != b.second) return a.second > b.second;  // голоси за спаданням
        return num(a.first) < num(b.first);                    // далі ID за зростанням
    });

    std::string out;
    for (std::size_t i = 0; i < rank.size(); ++i) {
        if (i) out += ',';
        out += rank[i].first + "=" + std::to_string(rank[i].second);
    }
    return out + ";" + std::to_string(total);
}

bool HelperLink::alive() const { return impl_->running; }
pid_t HelperLink::pid() const { return getpid(); }  // у заглушці окремого процесу немає

void HelperLink::stop() {
    std::lock_guard<std::mutex> lk(impl_->mu);
    impl_->running = false;
}
