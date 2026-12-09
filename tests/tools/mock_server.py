#!/usr/bin/env python3
"""
MOCK-сервер IdeaBoard — ЛИШЕ для налагодження тестових інструментів (loadtest, check.py),
поки справжній C++ сервер ще не готовий. НЕ є частиною здачі і НЕ показується на захисті
як реалізація: справжні BoardServer і TallyService пишуть Бекенд-1 і Бекенд-2.

Реалізує протокол із README (конспект у CLAUDE.md): TCP 127.0.0.1:<port>, HELLO/START/ADD/
VOTE/LIST/RESULTS/PROBE/QUIT, події PHASE/IDEA/RESULT_READY, і дочірній процес-помічник,
з'єднаний двома pipe (stdin/stdout).

Запуск:  python3 tests/tools/mock_server.py --port 50707 [--ranking ranking.csv]
"""
import argparse
import os
import queue
import re
import signal
import socket
import subprocess
import sys
import threading
import time

IDEA_RE = re.compile(r"^I([1-9][0-9]?)$")


def idea_num(i):
    return int(i[1:])


# ------------------------------------------------------------------ помічник (дочірній процес)
def tally_main(ranking_path):
    ideas, votes = [], {}
    for raw in sys.stdin:
        f = raw.rstrip("\n").split(";")
        cmd = f[0]
        if cmd == "PROBE":
            print("ACK;" + f[1], flush=True)
        elif cmd == "IDEA":
            if f[1] not in ideas:
                ideas.append(f[1])
            votes.setdefault(f[1], 0)
            print("ACK;" + f[1], flush=True)
        elif cmd == "BALLOT":
            for i in filter(None, f[2].split(",")):
                votes[i] = votes.get(i, 0) + 1
        elif cmd == "TALLY":
            order = sorted(votes, key=lambda i: (-votes[i], idea_num(i)))
            total = sum(votes.values())
            rank = ",".join(f"{i}={votes[i]}" for i in order)
            tmp = ranking_path + ".tmp"
            with open(tmp, "w") as fh:
                fh.write("idea_id,votes\n")
                for i in order:
                    fh.write(f"{i},{votes[i]}\n")
                fh.write(f"total,{total}\ntop3,{' '.join(order[:3])}\n")
            os.replace(tmp, ranking_path)
            print(f"RANK;{rank};{total}", flush=True)
        elif cmd == "END":
            break


class Helper:
    """Серверна сторона: один запит за раз, тайм-аут 10 с."""

    def __init__(self, ranking):
        self.p = subprocess.Popen([sys.executable, os.path.abspath(__file__), "--tally-child", "--ranking", ranking],
                                  stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True, bufsize=1)
        self.q = queue.Queue()
        self.lock = threading.Lock()
        self.alive = True
        threading.Thread(target=self._reader, daemon=True).start()

    def _reader(self):
        for line in self.p.stdout:
            self.q.put(line.rstrip("\n"))
        self.alive = False
        self.p.wait()  # прибрати завершений процес (аналог waitpid), щоб не було зомбі
        self.q.put(None)

    def call(self, line, want_reply=True):
        with self.lock:
            if not self.alive:
                return None
            try:
                self.p.stdin.write(line + "\n")
                self.p.stdin.flush()
            except (BrokenPipeError, OSError):
                self.alive = False
                return None
            if not want_reply:
                return ""
            try:
                r = self.q.get(timeout=10)
            except queue.Empty:
                return None
            if r is None:
                self.q.put(None)
            return r

    def stop(self):
        try:
            self.call("END", want_reply=False)
            self.p.stdin.close()
        except Exception:
            pass
        self.p.wait(timeout=5)


# ------------------------------------------------------------------ сервер
class Board:
    def __init__(self, helper, log):
        self.helper, self.log = helper, log
        self.lock = threading.Lock()
        self.cv = threading.Condition(self.lock)
        self.phase, self.deadline = "IDLE", None
        self.vote_ms = 0
        self.ideas = {}  # id -> (author, text)
        self.votes = {}  # client -> [ids]
        self.ranking = None
        self.conns = {}  # client_id -> Conn
        threading.Thread(target=self._timer, daemon=True).start()

    def remaining(self, now):
        return max(0, int((self.deadline - now) * 1000)) if self.deadline else 0

    def _advance(self, now):
        """Під lock. Повертає список подій і прапорець «щойно закрилось»."""
        evts, closed = [], False
        if self.phase == "IDEAS" and now >= self.deadline:
            self.phase, self.deadline = "VOTING", self.deadline + self.vote_ms / 1000
            evts.append(f"EVT;PHASE;VOTING;{self.remaining(now)}")
        if self.phase == "VOTING" and now >= self.deadline:
            self.phase, self.deadline = "CLOSED", None
            evts.append("EVT;PHASE;CLOSED;0")
            closed = True
        return evts, closed

    def _after(self, evts, closed):
        """Поза lock: розсилка і підрахунок."""
        for e in evts:
            self.broadcast(e)
        if closed:
            with self.lock:
                ballots = {c: list(v) for c, v in self.votes.items() if v}
            ok = True
            for c, v in ballots.items():
                ok = ok and self.helper.call(f"BALLOT;{c};{','.join(v)}", want_reply=False) is not None
            r = self.helper.call("TALLY") if ok else None
            with self.lock:
                if r and r.startswith("RANK;"):
                    f = r.split(";")
                    order = [x.split("=")[0] for x in f[1].split(",") if x]
                    self.ranking = f"{f[1]};{','.join(order[:3])}"
                else:
                    self.ranking = "ERR"
            self.broadcast("EVT;RESULT_READY")

    def _timer(self):
        while True:
            with self.cv:
                while self.deadline is None:
                    self.cv.wait()
                self.cv.wait(timeout=max(0, self.deadline - time.monotonic()))
                evts, closed = self._advance(time.monotonic())
            self._after(evts, closed)

    def broadcast(self, line, skip=None):
        with self.lock:
            targets = [c for cid, c in self.conns.items() if cid != skip]
        for c in targets:
            c.send(line)

    def handle(self, conn, f):
        rid, cid, op, args = f[1], f[2], f[3], f[4:]
        now = time.monotonic()
        with self.lock:
            evts, closed = self._advance(now)
        self._after(evts, closed)

        def ok(*d):
            return ";".join(["RES", rid, "OK", *d])

        def err(code):
            return f"RES;{rid};ERR;{code}"

        if conn.cid is None and op != "HELLO":
            return err("BAD_STATE")
        if op == "HELLO":
            with self.lock:
                if conn.cid is not None or cid in self.conns:
                    return err("DUPLICATE")
                if not re.match(r"^(A|B|C|L([1-9]|10))$", cid):
                    return err("BAD_REQUEST")
                conn.cid = cid
                self.conns[cid] = conn
                return ok(str(os.getpid()), self.phase, str(self.remaining(now)))
        if cid != conn.cid:
            return err("BAD_REQUEST")
        if op == "PROBE":
            if len(args) != 1 or not args[0]:
                return err("BAD_REQUEST")
            r = self.helper.call("PROBE;" + args[0])
            return ok(args[0]) if r == "ACK;" + args[0] else err("HELPER_ERROR")
        if op == "QUIT":
            conn.quitting = True
            return ok()
        if op == "LIST":
            with self.lock:
                items = ",".join(f"{i}|{a}|{t}" for i, (a, t) in self.ideas.items())
                return ok(self.phase, str(self.remaining(now)), items)
        if op == "START":
            if cid != "A":
                return err("CONFLICT")
            try:
                a, b = int(args[0]), int(args[1])
            except (ValueError, IndexError):
                return err("BAD_REQUEST")
            if not (5000 <= a <= 60000 and 5000 <= b <= 60000):
                return err("BAD_REQUEST")
            with self.cv:
                if self.phase != "IDLE":
                    return err("BAD_STATE")
                self.phase, self.deadline, self.vote_ms = "IDEAS", now + a / 1000, b
                self.cv.notify_all()
            self.broadcast(f"EVT;PHASE;IDEAS;{a}")
            return ok()
        if op == "ADD":
            if len(args) != 2 or not IDEA_RE.match(args[0]) or not args[1] or len(args[1]) > 80 \
                    or any(ch in args[1] for ch in ",|"):
                return err("BAD_REQUEST")
            iid, text = args
            with self.lock:
                if self.phase != "IDEAS":
                    return err("BAD_STATE")
                if iid in self.ideas:
                    return err("DUPLICATE")
                if len(self.ideas) >= 20:
                    return err("BUSY")
            if self.helper.call(f"IDEA;{iid};{cid}") != "ACK;" + iid:
                return err("HELPER_ERROR")
            with self.lock:
                if iid in self.ideas:
                    return err("DUPLICATE")
                self.ideas[iid] = (cid, text)
            self.broadcast(f"EVT;IDEA;{iid};{cid};{text}", skip=cid)
            return ok()
        if op == "VOTE":
            if len(args) != 1:
                return err("BAD_REQUEST")
            with self.lock:
                if self.phase != "VOTING":
                    return err("BAD_STATE")
                if args[0] not in self.ideas:
                    return err("NOT_FOUND")
                v = self.votes.setdefault(cid, [])
                if args[0] in v:
                    return err("DUPLICATE")
                if len(v) >= 3:
                    return err("CONFLICT")
                v.append(args[0])
                return ok(f"{len(v)}/3")
        if op == "RESULTS":
            with self.lock:
                if self.phase != "CLOSED" or self.ranking is None:
                    return err("BAD_STATE")
                return err("HELPER_ERROR") if self.ranking == "ERR" else ok(self.ranking)
        return err("UNKNOWN_OP")


class Conn:
    def __init__(self, sock, board):
        self.sock, self.board = sock, board
        self.cid, self.quitting = None, False
        self.wlock = threading.Lock()

    def send(self, line):
        with self.wlock:
            try:
                self.sock.sendall((line + "\n").encode())
            except OSError:
                pass

    def run(self):
        buf = b""
        try:
            while not self.quitting:
                data = self.sock.recv(4096)
                if not data:
                    break
                buf += data
                while b"\n" in buf and not self.quitting:
                    line, buf = buf.split(b"\n", 1)
                    s = line.decode(errors="replace").rstrip("\r")
                    f = s.split(";")
                    if len(f) < 4 or f[0] != "REQ" or not f[1].isdigit():
                        self.send("RES;0;ERR;BAD_REQUEST")
                        continue
                    self.send(self.board.handle(self, f))
                if len(buf) > 512:
                    break
        except OSError:
            pass
        finally:
            with self.board.lock:
                if self.cid and self.board.conns.get(self.cid) is self:
                    del self.board.conns[self.cid]
            self.board.log(f"disconnect {self.cid} ({'QUIT' if self.quitting else 'EOF'})")
            self.sock.close()


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", type=int, default=50707)
    ap.add_argument("--ranking", default="ranking.csv")
    ap.add_argument("--tally-child", action="store_true")
    a = ap.parse_args()
    if a.tally_child:
        signal.signal(signal.SIGINT, signal.SIG_IGN)
        return tally_main(a.ranking)

    def log(msg):
        print(time.strftime("%H:%M:%S"), "[mock]", msg, flush=True)

    helper = Helper(a.ranking)
    board = Board(helper, log)
    srv = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    srv.bind(("127.0.0.1", a.port))
    srv.listen(16)
    log(f"MOCK server pid={os.getpid()} tally pid={helper.p.pid} port={a.port}")
    stop = threading.Event()
    signal.signal(signal.SIGTERM, lambda *_: (stop.set(), srv.close()))
    try:
        while not stop.is_set():
            try:
                s, _ = srv.accept()
            except OSError:
                break
            threading.Thread(target=Conn(s, board).run, daemon=True).start()
    except KeyboardInterrupt:
        pass
    helper.stop()
    log("stopped")


if __name__ == "__main__":
    main()
