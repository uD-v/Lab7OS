// Обгортки над системними викликами сокетів для клієнтської сторони.
// Реалізація — io.cpp, ціль CMake ib_common.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <sys/types.h>

#include "net_io.h"  // send_all(fd, data): повна відправка в циклі

namespace ib {

// socket(AF_INET, SOCK_STREAM) + connect() на 127.0.0.1:port.
// Повертає дескриптор (>= 0) або -1 і текст помилки в err.
int connect_local(std::uint16_t port, std::string& err);

// Один recv() із повтором при EINTR.
// > 0 — прочитано байтів; 0 — peer закрив з'єднання (EOF); -1 — помилка (errno).
ssize_t recv_some(int fd, char* buf, std::size_t len);

// Текст помилки для errno: strerror() + номер, напр. "Connection refused (111)".
std::string errno_text(int e);

}  // namespace ib
