// Мережевий шар BoardServer: TCP на 127.0.0.1, окремий потік на кожного
// клієнта, розбір запитів, відповіді та розсилка подій.
#pragma once

#include <csignal>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "board.h"
#include "helper_link.h"
#include "journal.h"

class Server {
public:
    Server(int port, Board& board, HelperLink& helper, Journal& journal);

    bool listen_local();  // socket + bind(127.0.0.1:port) + listen
    // Цикл accept. Повертається, коли stop_flag != 0; закриває всі з'єднання
    // й чекає завершення потоків клієнтів.
    void run(const volatile std::sig_atomic_t& stop_flag);

    // Розіслати події підключеним клієнтам (викликають різні потоки).
    void broadcast(const std::vector<Event>& events);

private:
    // Одне клієнтське з'єднання.
    struct Conn {
        int fd = -1;
        std::mutex write_mu;    // один запис у сокет за раз: RES і EVT не перемішаються
        bool closed = false;    // під write_mu: fd уже закрито
        std::string client_id;  // змінює лише потік цього клієнта (після HELLO)
    };

    struct Reply {
        std::string line;  // "RES;..."
        std::vector<Event> events;
        bool quit = false;
        std::string req_id, op;  // для журналу
    };

    void client_thread(std::shared_ptr<Conn> c);
    Reply process(const std::shared_ptr<Conn>& c, const std::string& line);
    Outcome do_add(const std::string& client, const std::vector<std::string>& args);

    bool send_line(Conn& c, const std::string& line);
    void kick(Conn& c);        // shutdown(): потік клієнта вийде з recv()
    void close_conn(Conn& c);  // close() під write_mu

    int port_;
    int listen_fd_ = -1;
    Board& board_;
    HelperLink& helper_;
    Journal& journal_;

    std::mutex reg_mu_;  // захищає by_id_ і all_
    std::map<std::string, std::shared_ptr<Conn>> by_id_;  // client_id -> з'єднання (після HELLO)
    std::vector<std::shared_ptr<Conn>> all_;              // усі з'єднання — для завершення

    std::vector<std::thread> threads_;  // потоки клієнтів (змінює лише потік accept)
};
