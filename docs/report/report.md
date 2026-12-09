# Звіт ЛР №7 — IdeaBoard (варіант 4)

> Робоча версія звіту, яку можна редагувати разом: https://claude.ai/artifact/Pdp8JRzSdPFPj6VMpE6ZDx (експорт у Word/PDF — меню документа).
> Цей файл — її копія в репозиторії станом на 9 грудня 2026.

## Титульна сторінка

**МІНІСТЕРСТВО ОСВІТИ І НАУКИ УКРАЇНИ**
**НАЦІОНАЛЬНИЙ УНІВЕРСИТЕТ «ЛЬВІВСЬКА ПОЛІТЕХНІКА»**
Кафедра програмного забезпечення

**ЗВІТ**
до лабораторної роботи № 7 з дисципліни «Операційні системи»
на тему «Організація взаємодії між процесами. Проєкт»
**Варіант 4 — IdeaBoard**

Група: ______ · Прийняв: ______ · Львів – 2026

| Роль | Учасник | GitHub |
| --- | --- | --- |
| Бекенд-1 — сервер BoardServer | Пущак А. (уточнити ПІБ) | lopez1k |
| Бекенд-2 — TallyService і pipe | Федоляк Л. | FedoliakLA |
| Фронт-1 — протокол, client_core, client_cli | Сидор Л. | Сидор Лілія |
| Фронт-2 — GUI-клієнт (Qt 6) | Самох А. (уточнити ПІБ) | Nastasiia |
| Тестування, вимірювання, звіт | Гапак Н. | nazarhapak |

## 1. Мета і середовище

**Мета:** оволодіти механізмами міжпроцесної взаємодії (IPC), навчитися проєктувати та реалізовувати обмін повідомленнями між незалежними процесами, узгоджувати їхню роботу, обробляти помилки комунікації та перевіряти коректність результатів; набути навичок командної розробки системного застосунку.

Основна реалізація — Linux, нативні POSIX API; порівняння з Windows API наведено в розділі 3.

| Параметр | Значення |
| --- | --- |
| ОС | Ubuntu 22.04, ядро Linux 6.8.0, aarch64 (віртуальна машина) — *замінити на машину команди після повторного T7* |
| CPU / RAM | 4 логічні ядра / 3,8 ГБ |
| Компілятор | GCC 11.4.0, C++17, `-Wall -Wextra -pthread`; для T7 — Release `-O2` |
| Збирання | CMake ≥ 3.16, усі програми в `build/bin/` |
| GUI | Qt 6 Widgets (лише каталог `gui/`, мережа — через власне ядро на POSIX-сокетах) |
| Тести | Python 3 (автоматизація T1–T6), `loadtest` на C++17 (T7) |
| Репозиторій | https://github.com/uD-v/Lab7OS |

## 2. Опис задачі і схема процесів

IdeaBoard — локальна служба командного мозкового штурму. Клієнт A запускає сеанс командою START. Фази IDEAS → VOTING → CLOSED змінюються автоматично за таймером сервера на монотонному годиннику. У фазі IDEAS учасники додають ідеї (до 20, текст до 80 символів), у фазі VOTING голосують: до 3 голосів за різні ідеї. Після закриття окремий процес TallyService рахує рейтинг, сервер надсилає всім `EVT;RESULT_READY`, а рейтинг зберігається в `ranking.csv`. Команда з п'яти осіб додатково реалізувала GUI-клієнт на Qt 6.

![Схема процесів IdeaBoard: два механізми IPC](img/architecture.png)

BoardServer — єдиний власник стану, тож клієнти ніколи не змінюють дані напряму: кожна дія проходить як запит через TCP. Сервер сам запускає TallyService як дочірній процес і з'єднується з ним двома анонімними каналами, перенаправленими на stdin і stdout помічника. Кожен процес пише власний журнал `logs/journal_<role>_<pid>.csv`.

## 3. Обґрунтування двох IPC і API Linux та Windows

Клієнти — незалежні процеси, тому між ними й сервером потрібен адресований канал; помічник — нащадок сервера, тому йому достатньо анонімних каналів.

**IPC №1 — TCP loopback (клієнти ↔ сервер).** Клієнти запускаються незалежно, їх кілька одночасно, кожному потрібне постійне двобічне з'єднання для запитів і push-подій (`EVT;PHASE`, `EVT;IDEA`). TCP дає впорядковану надійну доставку і однаковий API в Linux і Windows; адреса 127.0.0.1 не виводить службу в мережу. Межі повідомлень TCP не зберігає, тож протокол текстовий із роздільником `\n`.

**IPC №2 — два анонімні pipe (сервер ↔ TallyService).** Помічник — дочірній процес, якого сервер створює сам, тому імені в файловій системі не потрібно. Один pipe односпрямований, тож їх два: команди сервера йдуть у stdin помічника, відповіді — з його stdout. Коли помічник завершується, сервер бачить EOF на reply-pipe і одразу відповідає `HELPER_ERROR` (T6).

| Призначення | Linux (реалізовано) | Windows (аналог) |
| --- | --- | --- |
| Ініціалізація сокетів | не потрібна | `WSAStartup` / `WSACleanup` |
| Створити сокет | `socket(AF_INET, SOCK_STREAM \| SOCK_CLOEXEC, 0)` → fd або −1 | `socket(...)` → `SOCKET` або `INVALID_SOCKET` |
| Сервер | `setsockopt(SO_REUSEADDR)`, `bind(127.0.0.1)`, `listen`, `poll` + `accept4(SOCK_CLOEXEC)` | `bind`, `listen`, `accept` → `SOCKET_ERROR` при помилці |
| Клієнт | `connect`, `inet_pton`, `htons` | `connect`, `InetPtonA`, `htons` |
| Обмін | `send(MSG_NOSIGNAL)` у циклі, `recv` (0 = EOF) | `send`/`recv` з довжиною `int`, `WSAGetLastError` |
| Тайм-аути | `poll`, `SO_SNDTIMEO` | `WSAPoll`, `SO_SNDTIMEO` (DWORD, мс) |
| Закриття | `shutdown(SHUT_RDWR)`, `close` | `shutdown(SD_SEND)`, `closesocket` |
| Канали | `pipe2(fd, O_CLOEXEC)` | `CreatePipe` + `SetHandleInformation(HANDLE_FLAG_INHERIT, 0)` |
| Дочірній процес | `fork`, `dup2` на 0 і 1, `execl`, `_exit(127)` | `CreateProcessW` + `STARTF_USESTDHANDLES`, `bInheritHandles = TRUE` |
| Читання/запис каналу | `read`/`write` у циклі, `EINTR`, `EPIPE` | `ReadFile`/`WriteFile`, `ERROR_BROKEN_PIPE` |
| Очікування нащадка | `waitpid`, `WIFEXITED`/`WEXITSTATUS` | `WaitForSingleObject`, `GetExitCodeProcess`, `CloseHandle` |
| Сигнал запису в закритий канал | `signal(SIGPIPE, SIG_IGN)` → `EPIPE` | немає SIGPIPE, помилка з `WriteFile` |
| Монотонний час | `std::chrono::steady_clock` | `QueryPerformanceCounter` |
| CPU і пам'ять процесу | `/proc/<pid>/stat` (utime, stime), `/proc/<pid>/status` (VmRSS) | `GetProcessTimes`, `GetProcessMemoryInfo` (`WorkingSetSize`) |

## 4. Контракти

Обидва протоколи текстові: рядок UTF-8, поля через `;`, кінець кадру — `\n`. Поля не містять `;`, CR, LF; списки йдуть через `,` в одному полі. Запит ≤ 512 байтів, відповідь чи подія ≤ 4096 байтів разом із `\n`. Повний опис — у `README.md` репозиторію.

```
REQ;<request_id>;<client_id>;<OP>;<args...>
RES;<request_id>;OK;<data...>
RES;<request_id>;ERR;<code>
EVT;<type>;<data...>
```

`request_id` — додатне ціле, що зростає в межах з'єднання; на з'єднанні лише один незавершений REQ. Першим має бути `HELLO`, він прив'язує `client_id` (A, B, C або L1…L10) до з'єднання.

| OP | Аргументи | Відповідь OK | Можливі ERR |
| --- | --- | --- | --- |
| `HELLO` | — | `<server_pid>;<phase>;<remaining_ms>` | `DUPLICATE`, `BAD_REQUEST` |
| `START` | `<ideas_ms>;<vote_ms>` (5000…60000) | —, усім `EVT;PHASE;IDEAS` | `CONFLICT` (не A), `BAD_STATE`, `BAD_REQUEST` |
| `ADD` | `<I1…I99>;<текст ≤ 80>` | —, іншим `EVT;IDEA` | `BAD_STATE`, `DUPLICATE`, `BAD_REQUEST`, `BUSY`, `HELPER_ERROR` |
| `VOTE` | `<idea_id>` | `<used>/3` | `BAD_STATE`, `NOT_FOUND`, `DUPLICATE`, `CONFLICT` |
| `LIST` | — | `<phase>;<remaining_ms>;I1\|A\|текст,…` | — |
| `RESULTS` | — | `I3=3,I4=2,I1=1,I2=1;I3,I4,I1` | `BAD_STATE`, `HELPER_ERROR` |
| `PROBE` | `<token>` | `<token>` | `HELPER_ERROR`, `BAD_REQUEST` |
| `QUIT` | — | —, потім сервер закриває з'єднання | — |

Невідома команда → `UNKNOWN_OP`. Події: `EVT;PHASE;<IDEAS|VOTING|CLOSED>;<remaining_ms>`, `EVT;IDEA;<id>;<author>;<text>`, `EVT;RESULT_READY`.

**Правила варіанта.** START — лише клієнт A і лише з фази IDLE. Не більше 20 ідей (21-ша → `BUSY`). До 3 голосів за різні ідеї: повтор → `DUPLICATE`, четвертий → `CONFLICT`; ліміт рахується за `client_id` і не скидається перепідключенням. При рівній кількості голосів ідеї сортуються за числом ID за зростанням (I2 раніше за I10). Клієнти отримують лише залишок часу в мс, дедлайн на `steady_clock` тримає сервер.

**Протокол сервер ↔ TallyService (pipe), один активний запит за раз:**

| Сервер → TallyService | TallyService → сервер |
| --- | --- |
| `PROBE;<token>` | `ACK;<token>` |
| `IDEA;<idea_id>;<author>` | `ACK;<idea_id>` |
| `BALLOT;<client_id>;<id1>,<id2>,...` | без відповіді |
| `TALLY` | `RANK;I3=3,I4=2,I1=1,I2=1;<total>` або `ERR;<reason>` |
| `END` або закриття pipe | процес завершується |

## 5. Синхронізація і обробка помилок

Синхронізація тримається на трьох правилах: сервер — єдиний власник стану, під mutex стану немає жодного введення-виведення, а час міряється лише монотонним годинником. `sleep` для погодження не використовується.

| Механізм | Що захищає | Де |
| --- | --- | --- |
| `Board::mu_` (mutex стану) | фаза, дедлайн, ідеї, голоси, рейтинг | `server/board.cpp` |
| `advance_locked(now)` у кожній команді і в таймері | перехід фази рівно один раз; VOTE після дедлайну → `BAD_STATE`, навіть якщо таймер ще не прокинувся | `server/board.cpp` |
| `condition_variable::wait_until(deadline_)` | таймер спить до дедлайну або notify, без опитування | `Board::run_timer` |
| знімок бюлетенів → unlock → `helper.tally()` → lock | обмін із помічником (до 10 с) не блокує інших клієнтів | `Board::run_timer` |
| `Conn::write_mu` (mutex запису на з'єднання) | RES і EVT в один сокет не перемішуються | `server/server.cpp` |
| `reg_mu_` | реєстр з'єднань `client_id → Conn`; розсилка копіює список і надсилає поза ним | `server/server.cpp` |
| `HelperLink::io_mtx` | один обмін «запит → відповідь» з помічником за раз; BALLOT-и і TALLY йдуть підряд | `server/helper_link.cpp` |
| слот + `condition_variable` у HelperLink | потік-читач кладе відповідь і будить того, хто чекає (`wait_until`, 10 с) | `server/helper_link.cpp` |
| потік-читач клієнта + колбеки; GUI передає їх в UI-потік через `QMetaObject::invokeMethod` | віджети Qt змінюються лише з UI-потоку | `client_core/`, `gui/` |

**Обробка помилок.**

- **Часткові операції.** `send`/`write` викликаються в циклі до повної відправки; вхідні байти накопичуються в `LineBuffer` і ріжуться по `\n`; `EINTR` → повтор. Запит довший за 512 байтів — помилка кадру.
- **Розрив клієнта.** `recv` = 0 або помилка → сервер закриває з'єднання, звільняє `client_id` і пише `DISCONNECT` у журнал; голоси клієнта зберігаються (T5).
- **Повільний клієнт.** `SO_SNDTIMEO` на кожному сокеті: якщо клієнт не читає, `send` не висить вічно, клієнта від'єднують із записом у журнал.
- **Запис у закритий канал.** `SIGPIPE` ігнорується, `send` із `MSG_NOSIGNAL`; `EPIPE` на command-pipe означає, що помічник мертвий.
- **Завершення помічника.** Потік-читач бачить EOF, ставить `alive = false`, будить усіх, хто чекає, і забирає статус через `waitpid`, тож зомбі не лишається. Залежні запити (PROBE, ADD, RESULTS) одразу отримують `HELPER_ERROR`, LIST працює далі (T6).
- **Тайм-аут помічника.** Якщо відповіді немає 10 с, запит завершується `HELPER_ERROR`, а канал позначається розсинхронізованим: пізня відповідь не потрапить до чужого запиту.
- **Некоректні запити.** Сервер відповідає `ERR;<код>` і продовжує працювати (T4).
- **Коректне завершення.** Обробник SIGINT/SIGTERM лише ставить прапорець; цикл `poll` + `accept` його перевіряє, сервер робить `shutdown` клієнтських сокетів, `join` усіх потоків, надсилає помічнику `END`, закриває pipe і чекає його через `waitpid`. У всіх прогонах тестів сервер завершився з кодом 0.

## 6. Збирання і запуск

Залежності (Ubuntu 22.04+ або WSL2): `build-essential`, `cmake`, `python3`; для GUI — `qt6-base-dev`.

```bash
# збірка (усі програми — у build/bin/)
cmake -S . -B build && cmake --build build -j

# сервер: сам запускає tally, що лежить поруч
./build/bin/server --port 50707

# клієнти — у трьох окремих терміналах
./build/bin/ideaboard_gui --port 50707 --id A
./build/bin/client --port 50707 --id B      # консольний клієнт
./build/bin/client --port 50707 --id C

# PID усіх процесів (T1): PPID tally = PID server
ps -o pid,ppid,comm -C server,tally,client,ideaboard_gui

# автоматичні тести T1–T6
python3 tests/tools/check.py --server-cmd ./build/bin/server --ranking ./ranking.csv all

# T7: окрема Release-збірка
cmake -S . -B build-rel -DCMAKE_BUILD_TYPE=Release && cmake --build build-rel -j
tests/tools/run_t7.sh ./build-rel/bin/server ./build-rel/bin/loadtest 50707 3
```

Команди консольного клієнта: `start <ideas_ms> <vote_ms>`, `add <id> <текст>`, `vote <id>`, `list`, `results`, `probe <token>`, `raw <рядок протоколу>`, `quit`. Зупинка сервера — Ctrl+C або `kill -TERM`. Журнали й `ranking.csv` створюються в каталозі, з якого запущено сервер.

Повна збірка (CMake, Release, GCC 13 + Qt 6.4) дає `server`, `tally`, `client`, `ideaboard_gui`, `loadtest`, `helper_demo`, `qt_check` без жодного попередження. Без Qt 6 GUI просто пропускається, решта збирається.

## 7. Ключові фрагменти коду

Фрагменти взято з гілки `main`, перевірки помилок десь скорочено. *Кожен учасник перевіряє свій підрозділ і за потреби дописує пояснення.*

### 7.1 Бекенд-1: цикл accept і перехід фаз (`server/server.cpp`, `server/board.cpp`)

```cpp
while (!stop_flag) {
    pollfd p{listen_fd_, POLLIN, 0};
    int r = poll(&p, 1, 200);               // >0 — є підключення, 0 — тайм-аут, -1 — помилка
    if (r < 0) { if (errno == EINTR) continue; break; }
    if (r == 0) continue;                    // перевірити stop_flag
    int fd = accept4(listen_fd_, nullptr, nullptr, SOCK_CLOEXEC);  // новий fd клієнта
    timeval tv{kSendTimeoutSec, 0};
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);       // send() не висить вічно
    // ... реєстрація Conn і окремий потік client_thread
}
```

`poll` із тайм-аутом 200 мс потрібен, щоб цикл періодично перевіряв прапорець завершення: `accept` сам по собі заблокувався б назавжди. `accept4` із `SOCK_CLOEXEC` не дає сокету потрапити в помічника після `exec`.

```cpp
// Викликається під mu_ і таймером, і КОЖНОЮ командою.
void Board::advance_locked(Clock::time_point now, std::vector<Event>& events) {
    while ((phase_ == Phase::Ideas || phase_ == Phase::Voting) && now >= deadline_) {
        if (phase_ == Phase::Ideas) {
            phase_ = Phase::Voting;
            deadline_ += vote_dur_;          // відлік від дедлайну, а не від now
            events.push_back({"EVT;PHASE;VOTING;" + std::to_string(remaining_ms_locked(now)), ""});
        } else {
            phase_ = Phase::Closed;
            events.push_back({"EVT;PHASE;CLOSED;0", ""});
            cv_.notify_all();                // розбудити таймер для підрахунку
        }
    }
}
```

### 7.2 Бекенд-2: запуск помічника (`server/helper_link.cpp`)

```cpp
int cmd[2], rep[2];
pipe2(cmd, O_CLOEXEC);                       // сервер → помічник
pipe2(rep, O_CLOEXEC);                       // помічник → сервер
pid_t child = fork();                        // батькові — PID дитини, дитині — 0, -1 — помилка
if (child == 0) {
    if (dup2(cmd[0], STDIN_FILENO) == -1) _exit(126);
    if (dup2(rep[1], STDOUT_FILENO) == -1) _exit(126);
    close(cmd[0]); close(cmd[1]); close(rep[0]); close(rep[1]);
    execl(helper_path.c_str(), helper_path.c_str(), static_cast<char*>(nullptr));
    _exit(127);                              // exec повертається лише при помилці
}
close(cmd[0]); close(rep[1]);                // інакше EOF на reply-pipe ніколи не настане
```

Батько закриває кінці дитини: якби копія `rep[1]` лишилася відкритою, потік-читач не отримав би EOF після смерті помічника, і T6 завис би до тайм-ауту. Після EOF читач викликає `waitpid` і пише в журнал код завершення. TallyService пише `ranking.csv` атомарно: спершу в тимчасовий файл, потім `rename`.

### 7.3 Фронт-1: потік-читач клієнта (`client_core/client_core.cpp`)

```cpp
for (;;) {
    pollfd p{fd_, POLLIN, 0};
    int rc = ::poll(&p, 1, 200);              // не довше 200 мс, щоб перевіряти тайм-аут запиту
    if (rc < 0) { if (errno == EINTR) continue; break; }
    fail_pending_if(true, ErrorCode::TIMEOUT); // запит без відповіді 10 с → TIMEOUT
    if (rc == 0) continue;
    ssize_t n = recv_some(fd_, buf, sizeof(buf));
    if (n <= 0) break;                         // 0 — сервер закрив з'єднання
    lb.append(buf, static_cast<std::size_t>(n)); // один recv ≠ одне повідомлення
    // ... pop_line(): RES — за request_id, EVT — у колбек on_event
}
```

### 7.4 Фронт-2: передача результату в UI-потік (`gui/main_window.cpp`)

```cpp
startWorker([this, c, port, id] {
    QString err;
    const bool ok = c->connectToServer(port, id, &err);  // блокує робочий потік до відповіді HELLO
    QMetaObject::invokeMethod(this, [this, ok, err] {    // назад у UI-потік через чергу подій
        busy_ = false;
        if (!ok) showMessage("Не вдалося підключитися: " + err);
        updateControls();
    }, Qt::QueuedConnection);
});
```

Qt використовується лише для інтерфейсу: мережа працює через `client_core` на POSIX-сокетах, без `QTcpSocket`. Відлік фази показує `QTimer` із залишку в мс, який надіслав сервер.

### 7.5 Тестування: бар'єр і вимірювання RTT (`loadtest/loadtest.cpp`)

```cpp
gate.wait_all_arrived();                       // усі N потоків зробили HELLO
read_cpu_ms(server_pid, cpu0);                 // utime + stime з /proc/<pid>/stat
const Clock::time_point start = Clock::now();  // steady_clock: початок серії
gate.start(start);                             // notify_all — усі потоки стартують разом
gate.wait_all_finished();                      // кожен надіслав 50 PROBE послідовно
read_cpu_ms(server_pid, cpu1);
read_rss_kb(server_pid, rss);                  // VmRSS — ДО того, як клієнти надішлють QUIT
gate.allow_quit();
```

Бар'єр побудовано на `std::mutex` + `std::condition_variable` із предикатом, тому час підключення не потрапляє в T. RTT кожного запиту — `steady_clock` від `send` до повного рядка `RES`; відповідь зараховується успішною, лише якщо повернувся той самий токен.

## 8. Результати тестів T1–T7

Усі сім тестів пройшли: 83 з 83 автоматичних перевірок T1–T6 і 0 помилок у всіх дев'яти прогонах T7 (гілка `main`, 9 грудня 2026). Перед кожним тестом сервер перезапускався, клієнти A, B, C працювали як окремі процеси, а тести чекали подій протоколу, а не `sleep`. Детальні протоколи — `tests/T1_ipc.md` … `tests/T7_load.md`, автоматичні звіти — `tests/results/2026-12-09/`.

| Тест | Очікуваний результат | Фактичний результат | Перевірок |
| --- | --- | --- | --- |
| T1 IPC | A, B, C підключені одночасно; PROBE повертає свій токен через сервер і TallyService; ≥ 5 PID | три токени збіглися; 5 живих процесів, PPID tally = PID server | 7/7 |
| T2 Сценарій | I3=3, I4=2, I1=1, I2=1; 7 голосів; топ-3 I3, I4, I1; повтор C → I3 = `DUPLICATE`; VOTE після CLOSED = `BAD_STATE` | `RESULTS` = `OK;I3=3,I4=2,I1=1,I2=1;I3,I4,I1`; `ranking.csv` збігається; обидві помилки з правильними кодами | 28/28 |
| T3 Конкурентність | одночасні ADD/VOTE не гублються; той самий ID від двох — рівно один OK; VOTE на межі дедлайну узгоджений з рейтингом | усі паралельні запити OK; I5 → один OK + `DUPLICATE`; голос за 2 мс до дедлайну → `BAD_STATE` і в рейтинг не ввійшов | 11/11 |
| T4 Валідація | кожен некоректний запит → `ERR` з правильним кодом; інші сесії працюють | 21 некоректний запит — усі коди збіглися; після них PROBE, LIST, VOTE — OK | 25/25 |
| T5 Розрив | після `kill -9` клієнта сервер бачить EOF, звільняє ID; перепідключення з тим самим ID; ліміт голосів збережено | `DISCONNECT,EOF` у журналі; HELLO B через 36 мс — OK; 4-й голос → `CONFLICT`, повтор → `DUPLICATE` | 6/6 |
| T6 Помічник | після `kill` TallyService — швидкий `HELPER_ERROR`, LIST працює, немає зомбі | `HELPER_ERROR` за < 1 мс; журнал: «helper killed by signal 15»; LIST — OK; процесу немає | 6/6 |
| T7 Навантаження | S+E = 50·N для N = 1, 5, 10 | 50/0, 250/0, 500/0 у кожному з 3 повторів (розділ 9) | 9/9 |

**PID компонентів (T1 із трьома GUI-клієнтами, вивід `ps`).**

```
  PID  PPID STAT COMMAND
 1808     1 Sl   server
 1810  1808 S    tally
 1814     1 Sl   ideaboard_gui      # клієнт A
 1822     1 Sl   ideaboard_gui      # клієнт B
 1830     1 Sl   ideaboard_gui      # клієнт C
```

**Контрольний сценарій T2 у трьох GUI-клієнтах.** Після закриття голосування всі три вікна показують рейтинг I3=3, I4=2, I1=1, I2=1 і підсвічують топ-3; у журналі вікна C — `ERR;DUPLICATE` на повторний голос за I3, у вікні A — `ERR;BAD_STATE` на голос після CLOSED. Той самий сценарій пройшов і з трьома консольними клієнтами (`client_cli/scenarios/a.txt`, `b.txt`, `c.txt`).

![Три GUI-клієнти після контрольного сценарію T2](img/gui_t2.png)

**Вміст `ranking.csv` після T2** (пише TallyService):

```csv
rank,idea_id,author,votes
1,I3,B,3
2,I4,C,2
3,I1,A,1
4,I2,B,1
total_votes,7
top3,I3 I4 I1
```

**Фрагменти журналу сервера** (`time_iso,pid,role,client_id,req_id_or_evt,op,result`):

```
# T2: підрахунок після CLOSED
2026-12-09T12:38:40.483,24,server,-,-,TALLY,"OK I3=3,I4=2,I1=1,I2=1;I3,I4,I1 total=7"
# T5: клієнт B убитий без QUIT і перепідключився
2026-12-09T12:39:05.058,58,server,B,-,DISCONNECT,EOF
2026-12-09T12:39:05.094,58,server,B,1,HELLO,RES;1;OK;58;VOTING;14951
# T6: TallyService убитий сигналом SIGTERM
2026-12-09T12:39:05.216,68,server,A,3,PROBE,RES;3;ERR;HELPER_ERROR
2026-12-09T12:39:05.216,68,server,-,HELPER,READ,EOF from helper
2026-12-09T12:39:05.216,68,server,-,HELPER,STOP,helper killed by signal 15
2026-12-09T12:39:05.229,68,server,-,-,EXIT,clean shutdown
```

## 9. Дослідження продуктивності (T7)

Зі зростанням N від 1 до 10 середній RTT зріс у 5 разів (0,137 → 0,692 мс), а пропускна здатність лише у 1,9 разу (7 246 → 14 018 зап./с): вузьке місце — єдиний серіалізований обмін із TallyService.

**Методика.** Збірка Release (`-O2`). Для кожного N сервер перезапускався. `loadtest` відкривав N з'єднань L1…LN, чекав на бар'єрі, поки всі зроблять HELLO, і лише тоді вмикав відлік. Кожне з'єднання надсилало 50 PROBE з унікальними токенами послідовно; RTT — `steady_clock`, HELLO і QUIT не враховано. CPU сервера — різниця utime + stime з `/proc/<pid>/stat` на старті й у кінці серії; RAM — VmRSS з `/proc/<pid>/status` після серії, до QUIT. Кожне N — 3 повтори, у таблиці медіана.

Таблиця 19 – Результати досліду (медіана з 3 повторів)

| N | S/E | T, с | RTT сер., мс | S/T, зап./с | CPU, мс | RAM, КБ | CPU, % |
| --- | --- | --- | --- | --- | --- | --- | --- |
| 1 | 50/0 | 0,007 | 0,137 | 7 246 | 0 | 2 816 | 0,0 |
| 5 | 250/0 | 0,022 | 0,419 | 11 606 | 10 | 2 896 | 46,4 |
| 10 | 500/0 | 0,036 | 0,692 | 14 018 | 20 | 3 032 | 53,2 |

Сирі дані: `tests/t7/results.csv`, `tests/t7/rtt_N*_rep*.csv`, середовище — `tests/t7/environment.txt`.

Середовище: Ubuntu 22.04, Linux 6.8.0 aarch64, віртуальна машина, 4 ядра, 3,8 ГБ, GCC 11.4.0. *Перед здачею повторити `tests/tools/run_t7.sh` на машині, де буде демонстрація, і замінити цифри та рядок середовища.*

**Висновки.**

1. **RTT росте майже пропорційно N.** Кожен PROBE проходить через один канал до TallyService, а `HelperLink` пропускає лише один обмін за раз (`io_mtx`). Запит одного з'єднання чекає в черзі, поки обробляться запити інших, тож за N = 10 середній RTT у 5 разів більший, ніж за N = 1.
2. **Пропускна здатність виходить на плато.** Перехід 1 → 5 дає +60 %, а 5 → 10 лише +21 %. Оскільки кожне з'єднання надсилає запити послідовно, S/T ≈ N / RTT: 10 / 0,692 мс ≈ 14 450 зап./с проти виміряних 14 018 — вимірювання узгоджені. Синхронний обмін із одним помічником справді є вузьким місцем; розширити його можна лише кількома помічниками або конвеєрними запитами з ідентифікаторами.
3. **Пам'ять майже не змінюється:** +216 КБ від N = 1 до N = 10, тобто близько 24 КБ на з'єднання (використані сторінки стека потоку та буфери). Основну частину RSS займають код і бібліотеки.
4. **Похибки.** Серія триває 7–36 мс, а `/proc/<pid>/stat` рахує CPU тактами по 10 мс (`CLK_TCK` = 100). Тому за N = 1 ΔCPU = 0, а CPU% — лише оцінка (у повторах N = 10 від 10 до 20 мс). Медіана з трьох повторів згладжує випадкові затримки планувальника. Точніше CPU можна виміряти через `clock_gettime(CLOCK_PROCESS_CPUTIME_ID)` усередині сервера.

## 10. Репозиторій, внесок і висновки

Репозиторій: https://github.com/uD-v/Lab7OS. Кожна роль працювала у своїй гілці (`backend-1`, `backend-2`, `frontend-1`, `frontend-2`, `tester`), злиття в `main` — через Pull Request #1–#5.

| Учасник | Роль | Внесок |
| --- | --- | --- |
| Пущак А. (lopez1k) | Бекенд-1 | `server/`: сокети, потік на клієнта, стан дошки, таймер фаз, розсилка подій, коректне завершення; тимчасові `common/journal.h`, `protocol.h`; злиття PR |
| Федоляк Л. (FedoliakLA) | Бекенд-2 | `tally/`: TallyService, атомарний `ranking.csv`; `server/helper_link.cpp`: pipe, fork, dup2, exec, потік-читач, waitpid; `helper_demo` |
| Сидор Л. | Фронт-1 | `client_core/` (мережеве ядро + Qt-адаптер), `client_cli/` із сценаріями A, B, C |
| Самох А. (Nastasiia) | Фронт-2 | `gui/`: GUI-клієнт на Qt 6 Widgets, відлік фази, список ідей, голосування, рейтинг |
| Гапак Н. (nazarhapak) | Тестування | `loadtest/` (T7), `tests/` (сценарії T1–T7, автоматична перевірка, скрипти вимірювань і журналів), прогони T1–T7, інтеграційна збірка клієнтів (`common/io.h`, `ib_common`), звіт |

**Використання ШІ.**

| Учасник | Інструмент | Мета | Як перевіряли |
| --- | --- | --- | --- |
| Гапак Н. | Claude (Anthropic) | каркас `loadtest`, скрипти T1–T7, чернетка звіту | збірка з `-Wall -Wextra` без попереджень; скрипти перевірено на заглушці, потім на справжньому сервері; очікувані результати звірено з методичкою; код прочитано й пояснено самостійно |
| Гапак Н. | Claude (Anthropic) | `common/io.h`, клієнтська частина `common/protocol.h` (Response, Event, ErrorCode, розбір RES/EVT), `common/CMakeLists.txt` (`ib_common`), підключення `client_core`, `client_cli`, `gui` до збірки — бракувало, щоб зібралися клієнти | збірка без попереджень; T2 пройдено трьома `client` і трьома `ideaboard_gui`; `qt_check` підтвердив, що слоти Qt виконуються в UI-потоці. *Фронт-1 має переглянути ці файли і вміти їх пояснити* |
| *уточнити* | Claude (Anthropic) | коміти автора «Claude» у `main`: інтеграція tally у збірку, фікс зомбі T6 у HelperLink, перенесення GUI у `gui/`, README | *заповнити тому, хто це робив* |
| *інші учасники* |  | *якщо використовували — дописати рядок* |  |

**Висновки.** Команда реалізувала локальну багатопроцесну службу IdeaBoard із двома реальними механізмами IPC: TCP loopback між клієнтами й сервером і два анонімні pipe між сервером і дочірнім TallyService. Сервер обслуговує кілька постійних з'єднань одночасно, змінює фази за монотонним таймером і контрольовано реагує на некоректні запити, розрив клієнта й смерть помічника. Контрольний сценарій дав очікуваний рейтинг I3=3, I4=2, I1=1, I2=1, усі тести T1–T7 пройшли. Дослід T7 показав, що вузьке місце системи — серіалізований обмін із єдиним помічником, а пам'ять при цьому зростає незначно.

**Що зробити перед здачею:**

- [ ] Фронт-1: переглянути `common/io.h` і клієнтську частину `common/protocol.h`, які дописано для збірки клієнтів
- [ ] Усі: перевірити свій підрозділ у розділах 7 і 10, дописати ПІБ і групу
- [ ] Тестування: повторити T7 на машині для демонстрації
