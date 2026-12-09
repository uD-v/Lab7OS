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
