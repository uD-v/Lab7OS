// ТИМЧАСОВА мінімальна версія, щоб сервер збирався.
// Власник модуля — Фронт-1; він може замінити реалізацію, зберігши інтерфейс.
#pragma once

#include <cstddef>
#include <string>

// TCP і pipe передають потік байтів: один recv() може містити пів повідомлення
// або кілька повідомлень одразу. LineBuffer накопичує байти й віддає
// повні рядки, що закінчуються '\n'.
class LineBuffer {
public:
    enum class Status { Line, NeedMore, TooLong };

    // max_line — максимальна довжина рядка разом із '\n' (для запитів — 512).
    explicit LineBuffer(std::size_t max_line) : max_line_(max_line) {}

    void append(const char* data, std::size_t n) { buf_.append(data, n); }

    // Line     — у out повний рядок без '\n' (і без '\r' перед ним);
    // NeedMore — повного рядка ще немає, треба читати далі;
    // TooLong  — рядок перевищив ліміт, з'єднання слід закрити.
    Status pop_line(std::string& out) {
        std::size_t pos = buf_.find('\n');
        if (pos == std::string::npos)
            return buf_.size() >= max_line_ ? Status::TooLong : Status::NeedMore;
        if (pos + 1 > max_line_)
            return Status::TooLong;
        out.assign(buf_, 0, pos);
        buf_.erase(0, pos + 1);
        if (!out.empty() && out.back() == '\r')
            out.pop_back();
        return Status::Line;
    }

private:
    std::string buf_;
    std::size_t max_line_;
};
