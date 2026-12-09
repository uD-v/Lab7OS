#!/usr/bin/env python3
"""
Автоматична перевірка інтеграційних тестів T1–T6 для IdeaBoard (ЛР №7, варіант 4).

Клієнти A, B, C — це ОКРЕМІ ПРОЦЕСИ (цей самий скрипт у режимі `_agent`), як вимагає
методичка. Головний процес керує ними через їхні stdin/stdout і порівнює
«очікуване» з «фактичним». Синхронізація — лише через події протоколу (EVT;PHASE…)
або скінченні тайм-аути, без sleep «на око».

Приклади:
  # сервер уже запущено вручну (у фазі IDLE), лише один тест:
  python3 tests/tools/check.py --port 50707 t1

  # скрипт сам перезапускає сервер перед кожним тестом (рекомендовано):
  python3 tests/tools/check.py --server-cmd "./build/server/server" --port 50707 \
          --ranking ./ranking.csv all

Результати кожного тесту зберігаються в tests/results/<Tn>_<час>.txt — це докази для звіту.
"""
import argparse
import datetime
import os
import random
import select
import shlex
import signal
import socket
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
RESULTS_DIR = os.path.normpath(os.path.join(HERE, "..", "results"))


# =====================================================================================
# Режим агента: окремий клієнтський процес
# =====================================================================================
class Conn:
    """TCP-з'єднання з сервером: буфер рядків, request_id, черга подій."""

    def __init__(self, port, cid):
        self.cid = cid
        self.sock = socket.create_connection(("127.0.0.1", port), timeout=5)
        self.sock.setblocking(True)
        self.buf = b""
        self.next_id = 1
        self.events = []

    def read_line(self, deadline):
        while b"\n" not in self.buf:
            left = deadline - time.monotonic()
            if left <= 0:
                raise TimeoutError
            r, _, _ = select.select([self.sock], [], [], left)
            if not r:
                raise TimeoutError
            data = self.sock.recv(4096)
            if not data:
                raise ConnectionError("сервер закрив з'єднання")
            self.buf += data
        line, self.buf = self.buf.split(b"\n", 1)
        return line.decode(errors="replace").rstrip("\r")

    def request_line(self, line, rid, timeout):
        self.sock.sendall((line + "\n").encode())
        deadline = time.monotonic() + timeout
        while True:
            s = self.read_line(deadline)
            f = s.split(";")
            if f[0] == "EVT":
                self.events.append(s)
            elif f[0] == "RES" and (rid is None or (len(f) > 1 and f[1] == str(rid))):
                return ";".join(f[2:])  # "OK;..." або "ERR;CODE"

    def request(self, op_args, timeout):
        rid = self.next_id
        self.next_id += 1
        return self.request_line(f"REQ;{rid};{self.cid};{op_args}", rid, timeout)

    def wait_event(self, prefix, timeout):
        deadline = time.monotonic() + timeout
        while True:
            for i, e in enumerate(self.events):
                if e.startswith(prefix):
                    return self.events.pop(i)
            s = self.read_line(deadline)
            if s.startswith("EVT"):
                self.events.append(s)


def agent_main(port, cid, no_hello):
    """Команди зі stdin (по одній на рядок):
         OP;args...            — звичайний REQ із наступним request_id → друкує OK;... / ERR;...
         RAW;<рядок з {id}>    — надіслати сирий рядок ({id} замінюється на наступний request_id)
         WAIT;<префікс>;<с>    — дочекатися події, що починається з EVT;<префікс>
         QUIT                  — QUIT і вихід
       Відповідь — один рядок у stdout. TIMEOUT / CLOSED — якщо не дочекалися."""
    out = sys.stdout

    def say(s):
        out.write(s + "\n")
        out.flush()

    try:
        c = Conn(port, cid)
        hello = "SKIPPED" if no_hello else c.request("HELLO", 10)
    except (OSError, TimeoutError) as e:
        say(f"START;{os.getpid()};CONNECT_FAILED {e}")
        return
    say(f"START;{os.getpid()};{hello}")
    for raw in sys.stdin:
        cmd = raw.rstrip("\n")
        try:
            if cmd.startswith("WAIT;"):
                prefix, t = cmd[5:].rsplit(";", 1)
                say(c.wait_event("EVT;" + prefix, float(t)))
            elif cmd.startswith("RAW;"):
                rid = c.next_id
                c.next_id += 1
                say(c.request_line(cmd[4:].replace("{id}", str(rid)), None, 10))
            elif cmd == "QUIT":
                say(c.request("QUIT", 3))
                return
            else:
                say(c.request(cmd, 12))
        except TimeoutError:
            say("TIMEOUT")
        except (ConnectionError, OSError) as e:
            say(f"CLOSED {e}")
            return


# =====================================================================================
# Керування агентами з головного процесу
# =====================================================================================
class Agent:
    def __init__(self, port, cid, no_hello=False):
        args = [sys.executable, os.path.abspath(__file__), "_agent", "--port", str(port), "--id", cid]
        if no_hello:
            args.append("--no-hello")
        self.cid = cid
        self.p = subprocess.Popen(args, stdin=subprocess.PIPE, stdout=subprocess.PIPE)
        self.buf = b""
        start = self.read(15).split(";", 2)
        self.pid = self.p.pid
        self.hello = start[2] if len(start) > 2 else "NO_START"
        self.last_recv = None  # монотонний час отримання останнього рядка

    def read(self, timeout):
        deadline = time.monotonic() + timeout
        fd = self.p.stdout.fileno()
        while b"\n" not in self.buf:
            left = deadline - time.monotonic()
            if left <= 0:
                return "NO_ANSWER"
            r, _, _ = select.select([fd], [], [], left)
            if not r:
                return "NO_ANSWER"
            data = os.read(fd, 4096)
            if not data:
                return "AGENT_EXITED"
            self.buf += data
        line, self.buf = self.buf.split(b"\n", 1)
        self.last_recv = time.monotonic()
        return line.decode()

    def send(self, cmd):
        try:
            self.p.stdin.write((cmd + "\n").encode())
            self.p.stdin.flush()
        except (BrokenPipeError, OSError):
            pass

    def cmd(self, cmd, timeout=15):
        self.send(cmd)
        return self.read(timeout)

    def wait(self, prefix, timeout):
        return self.cmd(f"WAIT;{prefix};{timeout}", timeout + 3)

    def quit(self):
        if self.p.poll() is None:
            self.cmd("QUIT", 5)
            try:
                self.p.wait(timeout=3)
            except subprocess.TimeoutExpired:
                self.p.kill()

    def kill9(self):
        os.kill(self.pid, signal.SIGKILL)
        self.p.wait()


def parallel(pairs, timeout=15):
    """Надіслати команди кільком агентам майже одночасно, потім зібрати відповіді."""
    for a, c in pairs:
        a.send(c)
    return [a.read(timeout) for a, _ in pairs]


# =====================================================================================
# Звіт про перевірки
# =====================================================================================
class Report:
    def __init__(self, name):
        self.name = name
        self.lines = []
        self.passed = self.failed = 0
        self.log(f"===== {name} — {datetime.datetime.now().isoformat(timespec='seconds')} =====")

    def log(self, s):
        print(s, flush=True)
        self.lines.append(s)

    def check(self, what, expected, actual, ok=None):
        if ok is None:
            ok = actual == expected
        tag = "PASS" if ok else "FAIL"
        self.passed += ok
        self.failed += not ok
        self.log(f"[{tag}] {what}\n        очікувано: {expected}\n        фактично:  {actual}")
        return ok

    def save(self):
        os.makedirs(RESULTS_DIR, exist_ok=True)
        self.log(f"----- підсумок {self.name}: PASS {self.passed}, FAIL {self.failed}")
        fn = os.path.join(RESULTS_DIR, f"{self.name}_{datetime.datetime.now():%Y%m%d_%H%M%S}.txt")
        with open(fn, "w") as fh:
            fh.write("\n".join(self.lines) + "\n")
        print(f"Збережено: {fn}")
        return self.failed == 0


def ps_lines(pids):
    pids = [str(p) for p in pids if p]
    if not pids:
        return "(немає PID)"
    r = subprocess.run(["ps", "-o", "pid,ppid,stat,etime,args", "-p", ",".join(pids)],
                       capture_output=True, text=True)
    return r.stdout.rstrip()


def children_of(pid):
    r = subprocess.run(["ps", "-o", "pid=,stat=,comm=", "--ppid", str(pid)], capture_output=True, text=True)
    out = []
    for line in r.stdout.splitlines():
        f = line.split(None, 2)
        if len(f) == 3:
            out.append((int(f[0]), f[1], f[2]))
    return out


def server_pid_from_hello(hello):
    # HELLO → OK;<server_pid>;<phase>;<remaining_ms>
    f = hello.split(";")
    return int(f[1]) if len(f) > 1 and f[0] == "OK" and f[1].isdigit() else None


def parse_rank(results):
    # RESULTS → OK;I3=3,I4=2,I1=1,I2=1;I3,I4,I1
    f = results.split(";")
    if len(f) < 3 or f[0] != "OK":
        return None, None
    d = {}
    for item in filter(None, f[1].split(",")):
        k, _, v = item.partition("=")
        d[k] = int(v) if v.isdigit() else v
    return d, f[2]


# =====================================================================================
# Сервер: запуск/зупинка для кожного тесту
# =====================================================================================
def port_listening(port):
    hexport = f":{port:04X}"
    try:
        with open("/proc/net/tcp") as fh:
            for line in fh.readlines()[1:]:
                f = line.split()
                if f[1].endswith(hexport) and f[3] == "0A":  # 0A = LISTEN
                    return True
    except OSError:
        pass
    return False


class ServerRunner:
    def __init__(self, cmd, port, name):
        self.p = None
        if not cmd:
            return
        os.makedirs(RESULTS_DIR, exist_ok=True)
        self.logf = open(os.path.join(RESULTS_DIR, f"server_{name}.log"), "w")
        self.p = subprocess.Popen(shlex.split(cmd) + ["--port", str(port)], stdout=self.logf, stderr=subprocess.STDOUT)
        deadline = time.monotonic() + 10  # скінченний тайм-аут на старт
        while not port_listening(port):
            if self.p.poll() is not None or time.monotonic() > deadline:
                raise SystemExit(f"Сервер не почав слухати порт {port}; див. {self.logf.name}")
            time.sleep(0.05)

    def stop(self, rep):
        if not self.p:
            return
        self.p.send_signal(signal.SIGTERM)
        try:
            code = self.p.wait(timeout=5)
            rep.log(f"(сервер завершився після SIGTERM, код {code})")
        except subprocess.TimeoutExpired:
            rep.log("[WARN] сервер не завершився за 5 с після SIGTERM — kill -9 (перевірте коректне завершення)")
            self.p.kill()
            self.p.wait()
        self.logf.close()


# =====================================================================================
# Тести
# =====================================================================================
def t1(a, rep):
    """T1 IPC: три клієнтські процеси одночасно, PROBE через сервер і TallyService, PID."""
    ags = [Agent(a.port, c) for c in "ABC"]
    try:
        for ag in ags:
            rep.check(f"HELLO від {ag.cid} (процес {ag.pid})", "OK;<server_pid>;IDLE;0", ag.hello,
                      ag.hello.startswith("OK;"))
        tokens = {ag.cid: f"t1-{ag.cid}-{random.randint(1000, 9999)}" for ag in ags}
        answers = parallel([(ag, f"PROBE;{tokens[ag.cid]}") for ag in ags])
        for ag, ans in zip(ags, answers):
            rep.check(f"PROBE від {ag.cid}: токен повернувся", f"OK;{tokens[ag.cid]}", ans)
        spid = server_pid_from_hello(ags[0].hello)
        helpers = children_of(spid) if spid else []
        pids = [spid] + [h[0] for h in helpers] + [ag.pid for ag in ags]
        rep.log("Процеси (ps):\n" + ps_lines(pids))
        alive = [p for p in pids if p and os.path.exists(f"/proc/{p}")]
        rep.check("Одночасно живі процеси: сервер + помічник + 3 клієнти", ">= 5 різних PID",
                  f"{len(set(alive))} PID: {alive}", len(set(alive)) >= 5 and len(helpers) >= 1)
    finally:
        for ag in ags:
            ag.quit()


def t2(a, rep):
    """T2: контрольний сценарій варіанта 4."""
    A, B, C = (Agent(a.port, c) for c in "ABC")
    try:
        rep.check("A: START", "OK", A.cmd(f"START;{a.ideas_ms};{a.vote_ms}"))
        for ag in (A, B, C):
            ev = ag.wait("PHASE;IDEAS", 5)
            rep.check(f"{ag.cid} отримав EVT;PHASE;IDEAS", "EVT;PHASE;IDEAS;<ms>", ev, ev.startswith("EVT;PHASE;IDEAS"))
        rep.check("A: ADD I1", "OK", A.cmd("ADD;I1;Темна тема"))
        rep.check("B: ADD I2", "OK", B.cmd("ADD;I2;Нічний режим"))
        rep.check("B: ADD I3", "OK", B.cmd("ADD;I3;Пошук ідей"))
        rep.check("C: ADD I4", "OK", C.cmd("ADD;I4;Експорт у CSV"))
        e = C.wait("IDEA;I1", 3)
        rep.check("C отримав подію про ідею A", "EVT;IDEA;I1;A;Темна тема", e)
        lst = C.cmd("LIST")
        rep.check("C: LIST містить I1..I4", "OK;IDEAS;<ms>;I1|A|…,I2|B|…,I3|B|…,I4|C|…", lst,
                  all(f"{i}|" in lst for i in ("I1", "I2", "I3", "I4")))
        wait_s = a.ideas_ms / 1000 + 5
        for ag in (A, B, C):
            ev = ag.wait("PHASE;VOTING", wait_s)
            rep.check(f"{ag.cid} отримав EVT;PHASE;VOTING", "EVT;PHASE;VOTING;<ms>", ev, ev.startswith("EVT;PHASE;VOTING"))
        votes = [(A, "I1", "OK;1/3"), (A, "I3", "OK;2/3"),
                 (B, "I2", "OK;1/3"), (B, "I3", "OK;2/3"), (B, "I4", "OK;3/3"),
                 (C, "I3", "OK;1/3"), (C, "I4", "OK;2/3")]
        for ag, iid, exp in votes:
            rep.check(f"{ag.cid}: VOTE {iid}", exp, ag.cmd(f"VOTE;{iid}"))
        rep.check("C: повторний VOTE I3", "ERR;DUPLICATE", C.cmd("VOTE;I3"))
        wait_s = a.vote_ms / 1000 + 5
        ev = A.wait("PHASE;CLOSED", wait_s)
        rep.check("A отримав EVT;PHASE;CLOSED", "EVT;PHASE;CLOSED…", ev, ev.startswith("EVT;PHASE;CLOSED"))
        rep.check("A отримав EVT;RESULT_READY", "EVT;RESULT_READY", A.wait("RESULT_READY", 12))
        res = A.cmd("RESULTS")
        rank, top = parse_rank(res)
        rep.check("RESULTS: рейтинг", {"I3": 3, "I4": 2, "I1": 1, "I2": 1}, rank)
        rep.check("RESULTS: порядок і топ-3", "OK;I3=3,I4=2,I1=1,I2=1;I3,I4,I1", res)
        rep.check("Усього голосів", 7, sum(rank.values()) if rank else None)
        rep.check("A: VOTE після CLOSED", "ERR;BAD_STATE", A.cmd("VOTE;I2"))
        if a.ranking:
            if os.path.exists(a.ranking):
                with open(a.ranking) as fh:
                    content = fh.read()
                rep.log(f"Вміст {a.ranking}:\n{content}")
                rep.check("ranking.csv містить усі 4 ідеї", "I1..I4", content,
                          all(i in content for i in ("I1", "I2", "I3", "I4")))
            else:
                rep.check("ranking.csv існує", a.ranking, "файл не знайдено", False)
    finally:
        for ag in (A, B, C):
            ag.quit()


def t3(a, rep):
    """T3: конкурентність + VOTE на межі дедлайну."""
    A, B, C = (Agent(a.port, c) for c in "ABC")
    try:
        rep.check("A: START", "OK", A.cmd(f"START;{a.ideas_ms};{a.vote_ms}"))
        r = parallel([(A, "ADD;I1;Ідея A"), (B, "ADD;I2;Ідея B"), (C, "PROBE;t3-c-1")])
        rep.check("Одночасно: A ADD I1, B ADD I2, C PROBE", ["OK", "OK", "OK;t3-c-1"], r)
        r = parallel([(A, "ADD;I3;Ще ідея A"), (B, "ADD;I4;Ще ідея B"), (C, "LIST")])
        rep.check("Одночасно: A ADD I3, B ADD I4, C LIST", "OK, OK, OK;IDEAS;…", r,
                  r[0] == "OK" and r[1] == "OK" and r[2].startswith("OK;IDEAS"))
        r = parallel([(A, "ADD;I5;Гонка A"), (B, "ADD;I5;Гонка B")])
        rep.check("Одночасно той самий ID I5 від A і B: рівно один OK", "один OK, один ERR;DUPLICATE", r,
                  sorted(r) == ["ERR;DUPLICATE", "OK"])
        lst = C.cmd("LIST")
        n = len(lst.split(";")[3].split(",")) if lst.count(";") >= 3 else 0
        rep.check("LIST: стан узгоджений — рівно 5 ідей", 5, n)

        ev = C.wait("PHASE;VOTING", a.ideas_ms / 1000 + 5)
        t_evt = C.last_recv
        A.wait("PHASE;VOTING", 5)
        B.wait("PHASE;VOTING", 5)
        remaining_ms = int(ev.split(";")[3]) if ev.count(";") >= 3 else a.vote_ms
        rep.log(f"VOTING почалась, залишок {remaining_ms} мс")
        r = parallel([(A, "VOTE;I1"), (B, "VOTE;I1"), (C, "LIST")])
        rep.check("Одночасно: A і B голосують за I1, C — LIST", "OK;1/3, OK;1/3, OK;…", r,
                  r[0] == "OK;1/3" and r[1] == "OK;1/3" and r[2].startswith("OK;VOTING"))
        r = parallel([(A, "VOTE;I2"), (B, "VOTE;I2"), (C, "PROBE;t3-c-2")])
        rep.check("Одночасно: A і B за I2, C — PROBE", ["OK;2/3", "OK;2/3", "OK;t3-c-2"], r)
        r = parallel([(A, "VOTE;I3"), (B, "VOTE;I4")])
        rep.check("Одночасно: A за I3, B за I4", ["OK;3/3", "OK;3/3"], r)

        # Голос C рівно на межі дедлайну: цілимося в момент «дедлайн − 2 мс».
        # Це не синхронізація, а навмисний вибір моменту відправки.
        target = t_evt + remaining_ms / 1000 - 0.002
        delay = target - time.monotonic()
        if delay > 0:
            time.sleep(delay)
        edge = C.cmd("VOTE;I5")
        rep.check("C: VOTE I5 на межі дедлайну", "OK;1/3 або ERR;BAD_STATE", edge,
                  edge in ("OK;1/3", "ERR;BAD_STATE"))
        A.wait("PHASE;CLOSED", 5)
        rep.check("A отримав EVT;RESULT_READY", "EVT;RESULT_READY", A.wait("RESULT_READY", 12))
        rank, _ = parse_rank(A.cmd("RESULTS"))
        exp = {"I1": 2, "I2": 2, "I3": 1, "I4": 1, "I5": 1 if edge == "OK;1/3" else 0}
        rep.check("Жоден голос не загубився (з урахуванням голосу на межі)", exp, rank,
                  rank is not None and all(rank.get(k, 0) == v for k, v in exp.items()))
    finally:
        for ag in (A, B, C):
            ag.quit()


def t4(a, rep):
    """T4: валідація — сервер повертає ERR, інші сесії живі."""
    A, B, C = (Agent(a.port, c) for c in "ABC")
    try:
        X = Agent(a.port, "C", no_hello=True)
        rep.check("Нове з'єднання: LIST до HELLO", "ERR;BAD_STATE", X.cmd("RAW;REQ;{id};C;LIST"))
        X.quit()
        D = Agent(a.port, "A")
        rep.check("HELLO з уже зайнятим ID A", "ERR;DUPLICATE", D.hello)
        D.p.kill()
        rep.check("Невідома команда FOO", "ERR;UNKNOWN_OP", A.cmd("FOO"))
        rep.check("client_id у REQ не збігається з прив'язаним", "ERR;BAD_REQUEST", A.cmd("RAW;REQ;{id};Z;LIST"))
        rep.check("START від B", "ERR;CONFLICT", B.cmd(f"START;{a.ideas_ms};{a.vote_ms}"))
        rep.check("START з фазою 100 мс (поза 5000…60000)", "ERR;BAD_REQUEST", A.cmd("START;100;100"))
        rep.check("START з нечисловим аргументом", "ERR;BAD_REQUEST", A.cmd("START;abc;5000"))
        rep.check("VOTE у фазі IDLE", "ERR;BAD_STATE", A.cmd("VOTE;I1"))
        rep.check("A: START (коректний)", "OK", A.cmd(f"START;{a.ideas_ms};{a.vote_ms}"))
        rep.check("Повторний START", "ERR;BAD_STATE", A.cmd(f"START;{a.ideas_ms};{a.vote_ms}"))
        rep.check("A: ADD I1", "OK", A.cmd("ADD;I1;Нормальна ідея"))
        rep.check("B: ADD I1 (повторний ID)", "ERR;DUPLICATE", B.cmd("ADD;I1;Інший текст"))
        rep.check("ADD з текстом 81 символ", "ERR;BAD_REQUEST", A.cmd("ADD;I2;" + "x" * 81))
        rep.check("ADD з текстом рівно 80 символів", "OK", A.cmd("ADD;I3;" + "y" * 80))
        rep.check("ADD з комою в тексті", "ERR;BAD_REQUEST", A.cmd("ADD;I4;а,б"))
        rep.check("ADD з ID X1 (не формат I<1..99>)", "ERR;BAD_REQUEST", A.cmd("ADD;X1;текст"))
        rep.check("ADD з ID I100", "ERR;BAD_REQUEST", A.cmd("ADD;I100;текст"))
        rep.check("ADD без тексту", "ERR;BAD_REQUEST", A.cmd("ADD;I5"))
        rep.check("VOTE у фазі IDEAS", "ERR;BAD_STATE", B.cmd("VOTE;I1"))
        rep.check("RESULTS до CLOSED", "ERR;BAD_STATE", C.cmd("RESULTS"))
        C.wait("PHASE;VOTING", a.ideas_ms / 1000 + 5)
        rep.check("ADD у фазі VOTING", "ERR;BAD_STATE", C.cmd("ADD;I9;Пізно"))
        rep.check("VOTE за неіснуючу I42", "ERR;NOT_FOUND", C.cmd("VOTE;I42"))
        rep.check("Після всіх помилок: C PROBE", "OK;t4-alive", C.cmd("PROBE;t4-alive"))
        r = B.cmd("LIST")
        rep.check("Після всіх помилок: B LIST", "OK;VOTING;…", r, r.startswith("OK;VOTING"))
        rep.check("Після всіх помилок: A VOTE I1", "OK;1/3", A.cmd("VOTE;I1"))
    finally:
        for ag in (A, B, C):
            ag.quit()


def t5(a, rep):
    """T5: клієнт убито без QUIT; ID звільняється; ліміт голосів зберігається."""
    A, B = Agent(a.port, "A"), Agent(a.port, "B")
    try:
        A.cmd(f"START;{a.ideas_ms};{max(a.vote_ms, 15000)}")
        for i in range(1, 5):
            A.cmd(f"ADD;I{i};Ідея {i}")
        B.wait("PHASE;VOTING", a.ideas_ms / 1000 + 5)
        r = [B.cmd(f"VOTE;I{i}") for i in (1, 2, 3)]
        rep.check("B використав 3 голоси", ["OK;1/3", "OK;2/3", "OK;3/3"], r)
        rep.log(f"kill -9 {B.pid} (клієнт B, без QUIT)")
        B.kill9()
        rep.check("A: PROBE після смерті B", "OK;t5-a", A.cmd("PROBE;t5-a"))
        r = A.cmd("LIST")
        rep.check("A: LIST після смерті B", "OK;VOTING;…", r, r.startswith("OK;VOTING"))
        # Сервер помічає EOF асинхронно — пробуємо HELLO повторно, скінченний тайм-аут 5 с.
        deadline = time.monotonic() + 5
        while True:
            B2 = Agent(a.port, "B")
            if B2.hello.startswith("OK") or time.monotonic() > deadline:
                break
            B2.p.kill()
            time.sleep(0.1)
        rep.check("B перепідключився з тим самим ID", "OK;…", B2.hello, B2.hello.startswith("OK"))
        rep.check("B: 4-й голос після перепідключення (ліміт збережено)", "ERR;CONFLICT", B2.cmd("VOTE;I4"))
        rep.check("B: повтор за I1 після перепідключення", "ERR;DUPLICATE", B2.cmd("VOTE;I1"))
        rep.log("Підказка: у журналі сервера має бути рядок про EOF/відключення B — додайте його у звіт.")
        B2.quit()
    finally:
        A.quit()


def t6(a, rep):
    """T6: kill TallyService → PROBE швидко дає HELPER_ERROR, LIST працює."""
    A, B = Agent(a.port, "A"), Agent(a.port, "B")
    try:
        rep.check("PROBE до вбивства помічника", "OK;t6-before", A.cmd("PROBE;t6-before"))
        spid = server_pid_from_hello(A.hello)
        helpers = children_of(spid) if spid else []
        rep.log("Дочірні процеси сервера: " + str(helpers))
        if not helpers:
            rep.check("Знайдено PID TallyService", "дочірній процес сервера", "не знайдено", False)
            return
        hpid = helpers[0][0]
        rep.log(f"kill {hpid} (TallyService, SIGTERM)")
        os.kill(hpid, signal.SIGTERM)
        t0 = time.monotonic()
        r = A.cmd("PROBE;t6-after", 15)
        dt = time.monotonic() - t0
        rep.check("PROBE після вбивства помічника", "ERR;HELPER_ERROR", r)
        rep.check("Без зависання: час відповіді", "< 10 с (бажано < 1 с)", f"{dt * 1000:.0f} мс", dt < 10)
        r = B.cmd("LIST")
        rep.check("B: LIST працює", "OK;IDLE;…", r, r.startswith("OK;"))
        rep.check("A: повторний PROBE теж HELPER_ERROR", "ERR;HELPER_ERROR", A.cmd("PROBE;t6-again"))
        state = [h for h in children_of(spid) if h[0] == hpid]
        rep.check("Помічник прибраний через waitpid (немає зомбі)", "процесу немає", state or "процесу немає",
                  not state or "Z" not in state[0][1])
    finally:
        A.quit()
        B.quit()


TESTS = {"t1": t1, "t2": t2, "t3": t3, "t4": t4, "t5": t5, "t6": t6}


def main():
    if len(sys.argv) > 1 and sys.argv[1] == "_agent":
        ap = argparse.ArgumentParser()
        ap.add_argument("_agent")
        ap.add_argument("--port", type=int, required=True)
        ap.add_argument("--id", required=True)
        ap.add_argument("--no-hello", action="store_true")
        x = ap.parse_args()
        return agent_main(x.port, x.id, x.no_hello)

    ap = argparse.ArgumentParser(description="Перевірка T1–T6 IdeaBoard")
    ap.add_argument("tests", nargs="+", help="t1 … t6 або all")
    ap.add_argument("--port", type=int, default=50707)
    ap.add_argument("--server-cmd", help="команда запуску сервера (без --port); тоді сервер перезапускається перед кожним тестом")
    ap.add_argument("--ranking", help="шлях до ranking.csv для перевірки в T2")
    ap.add_argument("--ideas-ms", type=int, default=6000)
    ap.add_argument("--vote-ms", type=int, default=6000)
    a = ap.parse_args()
    names = list(TESTS) if "all" in a.tests else a.tests
    if not a.server_cmd and len(names) > 1:
        print("Увага: без --server-cmd сервер не перезапускається, а більшості тестів потрібна фаза IDLE.")
    ok_all = True
    for n in names:
        rep = Report(n.upper())
        srv = ServerRunner(a.server_cmd, a.port, n.upper())
        try:
            TESTS[n](a, rep)
        except Exception as e:  # тест не має падати мовчки
            rep.check("Тест виконано без винятків", "—", repr(e), False)
        finally:
            srv.stop(rep)
        ok_all = rep.save() and ok_all
    sys.exit(0 if ok_all else 1)


if __name__ == "__main__":
    main()
