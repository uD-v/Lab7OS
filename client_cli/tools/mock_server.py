#!/usr/bin/env python3
"""ТЕСТОВИЙ МАКЕТ сервера IdeaBoard — лише для перевірки клієнта (client, QtClient),
поки справжній BoardServer (Бекенд-1) не готовий. НЕ частина проєкту і не IPC для звіту:
немає TallyService, PROBE повертається одразу, рейтинг рахується тут же.

    python3 client_cli/tools/mock_server.py --port 50707
"""
import argparse, asyncio, re, time

IDS = {"A", "B", "C"} | {f"L{i}" for i in range(1, 11)}
IDEA_RE = re.compile(r"^I([1-9][0-9]?)$")


class Board:
    def __init__(self):
        self.clients = {}      # client_id -> writer
        self.phase, self.deadline = "IDLE", 0.0
        self.ideas = {}        # idea_id -> (author, text)
        self.votes = {}        # client_id -> [idea_id]
        self.ready = False

    def remaining(self):
        return max(0, int((self.deadline - time.monotonic()) * 1000)) if self.phase in ("IDEAS", "VOTING") else 0

    def broadcast(self, line, skip=None):
        for cid, w in list(self.clients.items()):
            if cid != skip:
                w.write((line + "\n").encode())

    def ranking(self):
        cnt = {i: 0 for i in self.ideas}
        for vs in self.votes.values():
            for i in vs:
                cnt[i] += 1
        order = sorted(cnt, key=lambda i: (-cnt[i], int(i[1:])))
        return ",".join(f"{i}={cnt[i]}" for i in order), ",".join(order[:3])

    async def run_phases(self, ideas_ms, vote_ms):
        for name, ms in (("IDEAS", ideas_ms), ("VOTING", vote_ms)):
            self.phase, self.deadline = name, time.monotonic() + ms / 1000
            self.broadcast(f"EVT;PHASE;{name};{ms}")
            await asyncio.sleep(ms / 1000)
        self.phase = "CLOSED"
        self.broadcast("EVT;PHASE;CLOSED;0")
        self.ready = True
        self.broadcast("EVT;RESULT_READY")


board = Board()


def handle(conn, f):
    """conn: dict з полем 'id'. Повертає рядок відповіді."""
    if len(f) < 4 or f[0] != "REQ" or not f[1].isdigit() or int(f[1]) <= 0:
        return "RES;0;ERR;BAD_REQUEST"
    rid, cid, op, args = f[1], f[2], f[3], f[4:]
    ok = lambda *d: ";".join(["RES", rid, "OK", *d])
    err = lambda c: f"RES;{rid};ERR;{c}"
    if op == "QUIT":
        conn["quit"] = True
        return ok()
    if conn["id"] is None:
        if op != "HELLO":
            return err("BAD_STATE")
        if cid not in IDS or args:
            return err("BAD_REQUEST")
        if cid in board.clients:
            return err("DUPLICATE")
        conn["id"] = cid
        board.clients[cid] = conn["w"]
        return ok(str(__import__("os").getpid()), board.phase, str(board.remaining()))
    if cid != conn["id"]:
        return err("BAD_REQUEST")
    if op == "HELLO":
        return err("BAD_STATE")
    if op == "PROBE":
        return ok(args[0]) if len(args) == 1 and args[0] else err("BAD_REQUEST")
    if op == "LIST":
        items = ",".join(f"{i}|{a}|{t}" for i, (a, t) in sorted(board.ideas.items(), key=lambda x: int(x[0][1:])))
        return ok(board.phase, str(board.remaining()), items)
    if op == "START":
        if len(args) != 2 or not all(a.isdigit() and 5000 <= int(a) <= 60000 for a in args):
            return err("BAD_REQUEST")
        if cid != "A":
            return err("CONFLICT")
        if board.phase != "IDLE":
            return err("BAD_STATE")
        asyncio.get_event_loop().create_task(board.run_phases(int(args[0]), int(args[1])))
        return ok()
    if op == "ADD":
        if len(args) != 2 or not IDEA_RE.match(args[0]) or not args[1] or len(args[1]) > 80 \
                or any(c in args[1] for c in ",|"):
            return err("BAD_REQUEST")
        if board.phase != "IDEAS" or board.remaining() == 0:
            return err("BAD_STATE")
        if args[0] in board.ideas:
            return err("DUPLICATE")
        if len(board.ideas) >= 20:
            return err("BUSY")
        board.ideas[args[0]] = (cid, args[1])
        board.broadcast(f"EVT;IDEA;{args[0]};{cid};{args[1]}", skip=cid)
        return ok()
    if op == "VOTE":
        if len(args) != 1 or not IDEA_RE.match(args[0]):
            return err("BAD_REQUEST")
        if board.phase != "VOTING" or board.remaining() == 0:
            return err("BAD_STATE")
        if args[0] not in board.ideas:
            return err("NOT_FOUND")
        mine = board.votes.setdefault(cid, [])
        if args[0] in mine:
            return err("DUPLICATE")
        if len(mine) >= 3:
            return err("CONFLICT")
        mine.append(args[0])
        return ok(f"{len(mine)}/3")
    if op == "RESULTS":
        if not board.ready:
            return err("BAD_STATE")
        return ok(*board.ranking())
    return err("UNKNOWN_OP")


async def serve(reader, writer):
    conn = {"id": None, "w": writer, "quit": False}
    buf = b""
    try:
        while not conn["quit"]:
            chunk = await reader.read(4096)
            if not chunk:
                break
            buf += chunk
            while b"\n" in buf and not conn["quit"]:
                line, buf = buf.split(b"\n", 1)
                if len(line) + 1 > 512:
                    writer.write(b"RES;0;ERR;BAD_REQUEST\n")
                    continue
                writer.write((handle(conn, line.decode(errors="replace").rstrip("\r").split(";")) + "\n").encode())
            await writer.drain()
    finally:
        print(f"client {conn['id']} gone ({'QUIT' if conn['quit'] else 'EOF'})", flush=True)
        if conn["id"] and board.clients.get(conn["id"]) is writer:
            del board.clients[conn["id"]]
        writer.close()


async def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", type=int, default=50707)
    port = ap.parse_args().port
    srv = await asyncio.start_server(serve, "127.0.0.1", port)
    print(f"mock server on 127.0.0.1:{port}", flush=True)
    async with srv:
        await srv.serve_forever()

asyncio.run(main())
