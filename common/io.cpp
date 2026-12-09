#include "io.h"

#include <arpa/inet.h>
#include <cerrno>
#include <cstring>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

namespace ib {

std::string errno_text(int e) { return std::string(std::strerror(e)) + " (" + std::to_string(e) + ")"; }

int connect_local(std::uint16_t port, std::string& err) {
    // SOCK_CLOEXEC: дескриптор не успадкують процеси, запущені через exec.
    int fd = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) {
        err = "socket: " + errno_text(errno);
        return -1;
    }

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);  // порт у мережевому порядку байтів
    if (::inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr) != 1) {
        err = "inet_pton failed";
        ::close(fd);
        return -1;
    }

    // connect() може перерватися сигналом. Повторювати його після EINTR не можна:
    // з'єднання вже встановлюється у фоні, тож повідомляємо про помилку.
    if (::connect(fd, reinterpret_cast<const sockaddr*>(&addr), sizeof addr) < 0) {
        int e = errno;  // зберегти errno до close()
        err = "connect 127.0.0.1:" + std::to_string(port) + ": " + errno_text(e);
        ::close(fd);
        return -1;
    }
    return fd;
}

ssize_t recv_some(int fd, char* buf, std::size_t len) {
    for (;;) {
        ssize_t n = ::recv(fd, buf, len, 0);
        if (n < 0 && errno == EINTR) continue;  // перервано сигналом — повторити
        return n;
    }
}

}  // namespace ib
