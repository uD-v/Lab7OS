// ТИМЧАСОВА мінімальна версія, щоб сервер збирався.
// Власник модуля — Фронт-1; він може замінити реалізацію, зберігши інтерфейс.
#pragma once

#include <cerrno>
#include <cstddef>
#include <string>
#include <sys/socket.h>
#include <sys/types.h>

// send() може відправити лише частину буфера, тому відправляємо в циклі,
// доки не піде все. MSG_NOSIGNAL: запис у закритий сокет повертає -1/EPIPE
// замість сигналу SIGPIPE, який за замовчуванням завершив би процес.
// Повертає false при помилці, зокрема EAGAIN після тайм-ауту SO_SNDTIMEO.
inline bool send_all(int fd, const std::string& data) {
    const char* p = data.data();
    std::size_t left = data.size();
    while (left > 0) {
        ssize_t n = send(fd, p, left, MSG_NOSIGNAL);
        if (n < 0 && errno == EINTR)
            continue;               // перервано сигналом — повторити
        if (n <= 0)
            return false;
        p += n;
        left -= static_cast<std::size_t>(n);
    }
    return true;
}
