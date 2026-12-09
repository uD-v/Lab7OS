// Протокол IdeaBoard: розбір і формування рядків.
//  * split/join (глобальні, inline) — використовує сервер;
//  * namespace ib — типи й функції клієнтської сторони (client_core, client_cli, GUI),
//    реалізація в protocol.cpp, ціль CMake ib_common.
// Формат: поля через ';', кінець рядка '\n'.
//   REQ;<id>;<client_id>;<OP>;<args...>     RES;<id>;OK;<data...>
//   RES;<id>;ERR;<code>                      EVT;<type>;<data...>
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

// Розбиває рядок за роздільником, зберігаючи порожні поля:
// "a;;b" -> {"a", "", "b"}.
inline std::vector<std::string> split(const std::string& s, char sep) {
    std::vector<std::string> out;
    std::string cur;
    for (char ch : s) {
        if (ch == sep) {
            out.push_back(cur);
            cur.clear();
        } else {
            cur += ch;
        }
    }
    out.push_back(cur);
    return out;
}

inline std::string join(const std::vector<std::string>& parts, char sep) {
    std::string out;
    for (std::size_t i = 0; i < parts.size(); ++i) {
        if (i) out += sep;
        out += parts[i];
    }
    return out;
}

namespace ib {

constexpr std::uint16_t kDefaultPort = 50707;
constexpr std::size_t kMaxRequestBytes = 512;    // разом із '\n'
constexpr std::size_t kMaxResponseBytes = 4096;  // разом із '\n'

// Коди помилок протоколу + два клієнтські (TIMEOUT, DISCONNECTED),
// які сервер не надсилає: їх формує ClientCore сам.
enum class ErrorCode {
    NONE,          // відповідь OK
    BAD_REQUEST,
    UNKNOWN_OP,
    NOT_FOUND,
    CONFLICT,
    BAD_STATE,
    DUPLICATE,
    HELPER_ERROR,
    BUSY,
    TIMEOUT,       // клієнт: немає відповіді 10 с
    DISCONNECTED,  // клієнт: з'єднання закрилося, поки чекали відповідь
    UNKNOWN,       // сервер надіслав код, якого немає в цьому списку
};

const char* to_string(ErrorCode code);
ErrorCode error_code_from_string(const std::string& s);

struct Request {
    long long id = 0;
    std::string client_id;
    std::string op;
    std::vector<std::string> args;
};

struct Response {
    long long id = 0;
    bool ok = false;
    ErrorCode code = ErrorCode::NONE;  // має сенс лише коли ok == false
    std::vector<std::string> data;     // поля після OK
};

struct Event {
    std::string type;               // PHASE, IDEA, RESULT_READY
    std::vector<std::string> data;  // поля після типу
};

// "REQ;<id>;<client>;<OP>;<args...>\n". Порожній рядок — якщо якесь поле містить
// ';', CR чи LF або кадр довший за kMaxRequestBytes.
std::string format_request(const Request& r);

// "RES;..." -> Response. false — рядок не є коректною відповіддю.
bool parse_response(const std::string& line, Response& out);

// "EVT;<type>;..." -> Event. false — рядок не є коректною подією.
bool parse_event(const std::string& line, Event& out);

bool starts_with(const std::string& s, const std::string& prefix);

// Лише цифри, без знака, без провідних нулів, > 0, не більше 18 цифр.
bool parse_positive_int(const std::string& s, long long& out);

// Порт 1…65535.
bool parse_port(const std::string& s, std::uint16_t& out);

}  // namespace ib
