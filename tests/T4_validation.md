# T4. Валідація

**Що доводимо:** некоректний запит дає `ERR` з правильним кодом, а не падіння сервера; решта сесій працює далі.

## Передумови
Свіжий сервер, A, B, C підключені. Для «сирих» рядків — поле «сира команда» в GUI або `client_cli`, чи `nc 127.0.0.1 50707`.

## Кроки й очікуваний результат
| № | Хто / фаза | Запит | Очікувано | Фактично |
|---|---|---|---|---|
| 1 | нове з'єднання, без HELLO | `REQ;1;C;LIST` | `ERR;BAD_STATE` | |
| 2 | ще одне з'єднання | `HELLO` з ID `A` (A вже підключений) | `ERR;DUPLICATE` | |
| 3 | A | `REQ;n;A;FOO` | `ERR;UNKNOWN_OP` | |
| 4 | A | `REQ;n;Z;LIST` (чужий client_id) | `ERR;BAD_REQUEST` | |
| 5 | B, IDLE | `START 6000 6000` | `ERR;CONFLICT` (не A) | |
| 6 | A, IDLE | `START 100 100` | `ERR;BAD_REQUEST` (поза 5000…60000) | |
| 7 | A, IDLE | `START abc 5000` | `ERR;BAD_REQUEST` | |
| 8 | A, IDLE | `VOTE I1` | `ERR;BAD_STATE` | |
| 9 | A | `START 6000 6000` | `OK` | |
| 10 | A, IDEAS | `START 6000 6000` повторно | `ERR;BAD_STATE` | |
| 11 | A, IDEAS | `ADD I1 Нормальна ідея` | `OK` | |
| 12 | B, IDEAS | `ADD I1 Інший текст` | `ERR;DUPLICATE` | |
| 13 | A, IDEAS | `ADD I2 <81 символ>` | `ERR;BAD_REQUEST` | |
| 14 | A, IDEAS | `ADD I3 <рівно 80 символів>` | `OK` (межа включно) | |
| 15 | A, IDEAS | `ADD I4 а,б` (кома в тексті) | `ERR;BAD_REQUEST` | |
| 16 | A, IDEAS | `ADD X1 текст` / `ADD I100 текст` | `ERR;BAD_REQUEST` | |
| 17 | A, IDEAS | `ADD I5` без тексту | `ERR;BAD_REQUEST` | |
| 18 | B, IDEAS | `VOTE I1` | `ERR;BAD_STATE` | |
| 19 | C, IDEAS | `RESULTS` | `ERR;BAD_STATE` | |
| 20 | C, VOTING | `ADD I9 Пізно` | `ERR;BAD_STATE` | |
| 21 | C, VOTING | `VOTE I42` | `ERR;NOT_FOUND` | |
| 22 | C / B / A | `PROBE`, `LIST`, `VOTE I1` | `OK` — сесії живі | |

Додатково вручну (не в автотесті): рядок довший за 512 байтів, а також 21-ша ідея → `ERR;BUSY`.

Автоматично: `python3 tests/tools/check.py --server-cmd "./build/bin/server" t4`

## Докази (заповнити)
- Рядки журналу сервера з `ERR`: (вставити)
- Підтвердження, що PID сервера той самий до й після тесту: ___

**Висновок:** PASS (див. «Прогін 9 грудня 2026» нижче)

## Прогін 9 грудня 2026 (гілка main)

**Результат:** PASS, 25/25 (`results/2026-12-09/T4_20261209_123858.txt`).
- Усі 21 некоректний запит отримали очікуваний код помилки (таблиця вище збігається з фактичним).
- Після них C `PROBE` → OK, B `LIST` → `OK;VOTING;…`, A `VOTE I1` → `OK;1/3`; сервер завершився з кодом 0.
