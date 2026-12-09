// ТИМЧАСОВА мінімальна версія, щоб сервер збирався.
// Власник модуля — Фронт-1; він може замінити реалізацію, зберігши інтерфейс.
#pragma once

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

// =====================================================================
// Повідомлення протоколу для клієнтської сторони (Фронт-1).
// Формат: REQ;<id>;<client_id>;<OP>;<args...> / RES;<id>;OK|ERR;... / EVT;<type>;...
// =====================================================================
#include <cstdint>
#include <cstdlib>

namespace ib {

constexpr std::uint16_t kDefaultPort = 50707;
constexpr std::size_t kMaxRequestBytes = 512;    // разом із '\n'
constexpr std::size_t kMaxResponseBytes = 4096;  // разом із '\n'

// Коди помилок сервера + два клієнтські (TIMEOUT, DISCONNECTED).
enum class ErrorCode {
    NONE, BAD_REQUEST, UNKNOWN_OP, NOT_FOUND, CONFLICT, BAD_STATE,
    DUPLICATE, HELPER_ERROR, BUSY, TIMEOUT, DISCONNECTED, UNKNOWN
};

inline const char* to_string(ErrorCode c) {
    switch (c) {
        case ErrorCode::NONE: return "NONE";
        case ErrorCode::BAD_REQUEST: return "BAD_REQUEST";
        case ErrorCode::UNKNOWN_OP: return "UNKNOWN_OP";
        case ErrorCode::NOT_FOUND: return "NOT_FOUND";
        case ErrorCode::CONFLICT: return "CONFLICT";
        case ErrorCode::BAD_STATE: return "BAD_STATE";
        case ErrorCode::DUPLICATE: return "DUPLICATE";
        case ErrorCode::HELPER_ERROR: return "HELPER_ERROR";
        case ErrorCode::BUSY: return "BUSY";
        case ErrorCode::TIMEOUT: return "TIMEOUT";
        case ErrorCode::DISCONNECTED: return "DISCONNECTED";
        case ErrorCode::UNKNOWN: return "UNKNOWN";
    }
    return "UNKNOWN";
}

inline ErrorCode error_from_string(const std::string& s) {
    static const ErrorCode all[] = {
        ErrorCode::BAD_REQUEST, ErrorCode::UNKNOWN_OP, ErrorCode::NOT_FOUND, ErrorCode::CONFLICT,
        ErrorCode::BAD_STATE, ErrorCode::DUPLICATE, ErrorCode::HELPER_ERROR, ErrorCode::BUSY,
        ErrorCode::TIMEOUT, ErrorCode::DISCONNECTED};
    for (ErrorCode c : all)
        if (s == to_string(c)) return c;
    return ErrorCode::UNKNOWN;
}

struct Request {
    long long id = 0;
    std::string client_id;
    std::string op;
    std::vector<std::string> args;
};

struct Response {
    long long id = 0;
    bool ok = false;
    ErrorCode code = ErrorCode::NONE;   // лише коли ok == false
    std::vector<std::string> data;      // поля після OK
};

struct Event {
    std::string type;                   // PHASE, IDEA, RESULT_READY
    std::vector<std::string> data;
};

inline bool starts_with(const std::string& s, const char* prefix) {
    return s.rfind(prefix, 0) == 0;
}

// Поле не може містити ';' (роздільник), CR чи LF (кінець кадру).
inline bool field_is_valid(const std::string& f) {
    return f.find_first_of(";\r\n") == std::string::npos;
}

// Ціле > 0 без знаків і пробілів; false — якщо рядок не число або переповнення.
inline bool parse_positive_int(const std::string& s, long long& out) {
    if (s.empty() || s.size() > 18) return false;
    long long v = 0;
    for (char ch : s) {
        if (ch < '0' || ch > '9') return false;
        v = v * 10 + (ch - '0');
    }
    if (v <= 0) return false;
    out = v;
    return true;
}

inline bool parse_port(const std::string& s, std::uint16_t& port) {
    long long v = 0;
    if (!parse_positive_int(s, v) || v > 65535) return false;
    port = static_cast<std::uint16_t>(v);
    return true;
}

// Рядок REQ із '\n' у кінці; "" — якщо поле некоректне або кадр > 512 байтів.
inline std::string format_request(const Request& r) {
    if (!field_is_valid(r.client_id) || !field_is_valid(r.op) || r.op.empty()) return "";
    std::string line = "REQ;" + std::to_string(r.id) + ";" + r.client_id + ";" + r.op;
    for (const auto& a : r.args) {
        if (!field_is_valid(a)) return "";
        line += ";" + a;
    }
    line += "\n";
    return line.size() <= kMaxRequestBytes ? line : "";
}

// RES;<id>;OK;<data...>  або  RES;<id>;ERR;<code>
inline bool parse_response(const std::string& line, Response& out) {
    std::vector<std::string> f = split(line, ';');
    if (f.size() < 3 || f[0] != "RES") return false;
    long long id = 0;
    if (f[1] != "0" && !parse_positive_int(f[1], id)) return false;
    out = Response{};
    out.id = id;
    if (f[2] == "OK") {
        out.ok = true;
        out.data.assign(f.begin() + 3, f.end());
        return true;
    }
    if (f[2] == "ERR" && f.size() >= 4) {
        out.ok = false;
        out.code = error_from_string(f[3]);
        return true;
    }
    return false;
}

// EVT;<type>;<data...>
inline bool parse_event(const std::string& line, Event& out) {
    std::vector<std::string> f = split(line, ';');
    if (f.size() < 2 || f[0] != "EVT" || f[1].empty()) return false;
    out = Event{};
    out.type = f[1];
    out.data.assign(f.begin() + 2, f.end());
    return true;
}

}  // namespace ib
