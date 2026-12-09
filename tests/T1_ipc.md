# T1. IPC: три клієнти, PROBE через обидва механізми, PID

**Що доводимо:** застосунок справді використовує **два** механізми IPC (TCP loopback і два анонімні pipe) і одночасно працюють щонайменше **5 процесів**.

## Передумови
- Сервер запущено: `./build/server/server --port 50707`, він сам запускає TallyService.
- Фаза IDLE (сервер щойно стартував).

## Кроки
| № | Дія | Хто |
|---|---|---|
| 1 | Запустити три окремі клієнти: `client --port 50707 --id A`, `… --id B`, `… --id C` (три термінали або три GUI) | тестувальник |
| 2 | Кожен клієнт: `PROBE t1-A`, `PROBE t1-B`, `PROBE t1-C` | A, B, C |
| 3 | В окремому терміналі: `ps -o pid,ppid,stat,args -C server,tally,client` (або `ps -ef \| grep -E 'server\|tally\|client'`) | тестувальник |
| 4 | Показати, що TallyService — дочірній процес сервера (його PPID = PID сервера) | тестувальник |
| 5 | Показати pipe помічника: `ls -l /proc/<pid tally>/fd` (0 і 1 → `pipe:[…]`) і сокети сервера: `ls -l /proc/<pid server>/fd`, `ss -tnp \| grep 50707` | тестувальник |
| 6 | У журналах знайти шлях PROBE: клієнт → сервер → tally → сервер → клієнт | тестувальник |

Автоматично: `python3 tests/tools/check.py --server-cmd "./build/server/server" t1`

## Очікуваний результат
| Перевірка | Очікувано | Фактично |
|---|---|---|
| HELLO від A, B, C | `RES;1;OK;<server_pid>;IDLE;0` для кожного | |
| PROBE від A | `RES;2;OK;t1-A` (токен збігається) | |
| PROBE від B | `RES;2;OK;t1-B` | |
| PROBE від C | `RES;2;OK;t1-C` | |
| Кількість процесів | ≥ 5: server, tally, 3 клієнти; PPID tally = PID server | |
| fd 0 і 1 у tally | `pipe:[…]` (анонімні канали) | |
| Сокети | 1 слухальний на 127.0.0.1:50707 + 3 встановлені з'єднання | |
| Журнал | для кожного токена: рядок PROBE у сервері й ACK у tally | |

## Докази (заповнити)
- PID: server = ___, tally = ___, A = ___, B = ___, C = ___
- Вивід `ps`: (вставити)
- Вивід `ls -l /proc/<pid tally>/fd`: (вставити)
- Рядки журналу (`python3 tests/tools/merge_journals.py --op PROBE`): (вставити)
- Скриншот трьох клієнтів: `docs/report/img/t1.png`

**Висновок:** PASS / FAIL — ___
