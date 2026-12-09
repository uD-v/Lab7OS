// Клієнтська частина протоколу IdeaBoard (namespace ib). Див. protocol.h.
#include "protocol.h"

namespace ib {

namespace {

struct CodeName {
    ErrorCode code;
    const char* name;
};

constexpr CodeName kCodes[] = {
    {ErrorCode::NONE, "NONE"},
    {ErrorCode::BAD_REQUEST, "BAD_REQUEST"},
    {ErrorCode::UNKNOWN_OP, "UNKNOWN_OP"},
    {ErrorCode::NOT_FOUND, "NOT_FOUND"},
    {ErrorCode::CONFLICT, "CONFLICT"},
    {ErrorCode::BAD_STATE, "BAD_STATE"},
    {ErrorCode::DUPLICATE, "DUPLICATE"},
    {ErrorCode::HELPER_ERROR, "HELPER_ERROR"},
    {ErrorCode::BUSY, "BUSY"},
    {ErrorCode::TIMEOUT, "TIMEOUT"},
    {ErrorCode::DISCONNECTED, "DISCONNECTED"},
    {ErrorCode::UNKNOWN, "UNKNOWN"},
};

// Поле не може містити роздільник ';' і символи кінця рядка — інакше зламаємо кадр.
bool field_ok(const std::string& s) { return s.find_first_of(";\r\n") == std::string::npos; }

// RES-id: 0 допустимий (сервер відповідає RES;0;ERR;... на нерозбірний запит).
bool parse_id(const std::string& s, long long& out) {
    if (s == "0") {
        out = 0;
        return true;
    }
    return parse_positive_int(s, out);
}

}  // namespace

const char* to_string(ErrorCode code) {
    for (const auto& c : kCodes)
        if (c.code == code) return c.name;
    return "UNKNOWN";
}

ErrorCode error_code_from_string(const std::string& s) {
    for (const auto& c : kCodes)
        if (s == c.name) return c.code;
    return ErrorCode::UNKNOWN;
}

std::string format_request(const Request& r) {
    if (r.id <= 0 || r.client_id.empty() || r.op.empty()) return "";
    if (!field_ok(r.client_id) || !field_ok(r.op)) return "";
    std::string line = "REQ;" + std::to_string(r.id) + ";" + r.client_id + ";" + r.op;
    for (const auto& a : r.args) {
        if (!field_ok(a)) return "";
        line += ";" + a;
    }
    line += '\n';
    if (line.size() > kMaxRequestBytes) return "";
    return line;
}

bool parse_response(const std::string& line, Response& out) {
    std::vector<std::string> f = split(line, ';');
    if (f.size() < 3 || f[0] != "RES") return false;
    long long id = 0;
    if (!parse_id(f[1], id)) return false;

    Response r;
    r.id = id;
    if (f[2] == "OK") {
        r.ok = true;
        r.code = ErrorCode::NONE;
        r.data.assign(f.begin() + 3, f.end());
    } else if (f[2] == "ERR") {
        if (f.size() < 4) return false;
        r.ok = false;
        r.code = error_code_from_string(f[3]);
    } else {
        return false;
    }
    out = std::move(r);
    return true;
}

bool parse_event(const std::string& line, Event& out) {
    std::vector<std::string> f = split(line, ';');
    if (f.size() < 2 || f[0] != "EVT" || f[1].empty()) return false;
    Event e;
    e.type = f[1];
    e.data.assign(f.begin() + 2, f.end());
    out = std::move(e);
    return true;
}

bool starts_with(const std::string& s, const std::string& prefix) {
    return s.size() >= prefix.size() && s.compare(0, prefix.size(), prefix) == 0;
}

bool parse_positive_int(const std::string& s, long long& out) {
    if (s.empty() || s.size() > 18 || s[0] == '0') return false;
    long long v = 0;
    for (char c : s) {
        if (c < '0' || c > '9') return false;
        v = v * 10 + (c - '0');
    }
    out = v;
    return true;
}

bool parse_port(const std::string& s, std::uint16_t& out) {
    long long v = 0;
    if (!parse_positive_int(s, v) || v > 65535) return false;
    out = static_cast<std::uint16_t>(v);
    return true;
}

}  // namespace ib
