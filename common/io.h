// common/io.h — мережеві помічники клієнта (Фронт-1).
// Використовують client_core і client_cli. Сервер має власний цикл accept,
// тут лише те, що потрібно клієнту: connect_local, recv_some, errno_text.
#pragma once

#include "net_io.h"   // send_all(): відправка в циклі з MSG_NOSIGNAL

#include <arpa/inet.h>    // inet_pton, htons
#include <cerrno>
#include <cstdint>
#include <cstring>        // strerror
#include <netinet/in.h>   // sockaddr_in
#include <string>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>       // close

namespace ib {

// Текст помилки за кодом errno. errno треба зберегти ОДРАЗУ після виклику,
// бо будь-який наступний системний виклик може його перезаписати.
inline std::string errno_text(int e) {
    return std::string(std::strerror(e)) + " (errno " + std::to_string(e) + ")";
}

// socket() + connect() на 127.0.0.1:port.
// Повертає дескриптор (>= 0) або -1 і текст помилки в err.
inline int connect_local(std::uint16_t port, std::string& err) {
    // SOCK_CLOEXEC: дескриптор не потрапить у дочірні процеси після exec.
    int fd = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) {
        err = "socket: " + errno_text(errno);
        return -1;
    }
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);   // порт у мережевому порядку байтів
    if (::inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr) != 1) {
        err = "inet_pton failed";
        ::close(fd);
        return -1;
    }
    // connect(): 0 — з'єднано, -1 — помилка (ECONNREFUSED, якщо сервер не слухає).
    while (::connect(fd, reinterpret_cast<const sockaddr*>(&addr), sizeof addr) < 0) {
        if (errno == EINTR) continue;
        err = "connect: " + errno_text(errno);
        ::close(fd);
        return -1;
    }
    return fd;
}

// recv() з повтором при EINTR.
// >0 — прочитано байтів; 0 — peer закрив з'єднання (EOF); -1 — помилка (errno).
inline ssize_t recv_some(int fd, char* buf, std::size_t n) {
    for (;;) {
        ssize_t r = ::recv(fd, buf, n, 0);
        if (r < 0 && errno == EINTR) continue;
        return r;
    }
}

}  // namespace ib
