# Тестування IdeaBoard — з чого почати

Зона тестувальника: `loadtest/`, `tests/`, `docs/report/`.

## Що тут лежить
| Файл | Призначення |
|---|---|
| `T1_ipc.md` … `T6_helper.md` | сценарії T1–T6: кроки, **очікуваний** результат (уже заповнено), колонки «фактично» й «докази» (заповнити) |
| `T7_load.md` | методика навантажувального досліду і що писати у висновках |
| `tools/check.py` | автоматична перевірка T1–T6: клієнти A, B, C — окремі процеси, звіт PASS/FAIL у `tests/results/` |
| `tools/run_t7.sh` | уся серія T7 (N = 1, 5, 10 × 3 повтори, з перезапуском сервера) |
| `tools/t7_table.py` | таблиця 19 (медіани) з `tests/t7/results.csv` |
| `tools/merge_journals.py` | об'єднує `logs/journal_*.csv` усіх процесів за часом (для T1, T2, T5) |
| `tools/mock_server.py` | **заглушка** сервера, щоб налагоджувати тести, поки справжнього сервера ще немає. **Не здається і не показується як реалізація** |
| `../loadtest/` | тестовий клієнт T7 (C++17, POSIX sockets, потоки + бар'єр) |

## Типовий порядок
```bash
# 1. Зібрати все в Release
cmake -B build -DCMAKE_BUILD_TYPE=Release && cmake --build build -j

# 2. T1–T6 автоматично (сервер перезапускається перед кожним тестом)
python3 tests/tools/check.py --server-cmd "./build/server/server" --port 50707 \
        --ranking ./ranking.csv all

# 3. T7
tests/tools/run_t7.sh "./build/server/server" ./build/loadtest/loadtest 50707 3

# 4. Об'єднаний журнал для звіту
python3 tests/tools/merge_journals.py logs
```
Автотест не замінює ручну демонстрацію на захисті: T1 і T2 варто показати й наживо, на трьох GUI-клієнтах.

Поки сервера немає, інструменти можна перевірити на заглушці:
```bash
python3 tests/tools/check.py --server-cmd "python3 tests/tools/mock_server.py" all
```

## Що потрібно від команди (узгодити на першому тижні)
- **Фронт-1:** остаточний README з протоколом. Скрипти написані за конспектом із CLAUDE.md; якщо формат зміниться, оновити `check.py` (`parse_rank` і перевірки LIST). Формат журналу: `time_iso,pid,role,client_id,req_id_or_evt,op,result`, час ISO з мілісекундами.
- **Бекенд-1:** сервер приймає `--port`, коректно завершується за `SIGTERM` (потрібно для автоперезапуску), на старті пише свій PID і PID помічника. HELLO повертає `<server_pid>`.
- **Бекенд-2:** TallyService — дочірній процес сервера (PPID = PID сервера; так T1 і T6 знаходять його PID). Шлях до `ranking.csv` має бути відомий.
- **Усі:** розділи звіту у `docs/report/report.md` — кожен пише свою частину.

## Про sleep
Тести чекають **подій** (`EVT;PHASE;…`, `RESULT_READY`, порт у стані LISTEN) зі скінченним тайм-аутом. Єдиний навмисний `sleep` стоїть у T3: це не синхронізація, а вибір моменту, щоб надіслати VOTE рівно на межі дедлайну.
