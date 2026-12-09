#!/usr/bin/env python3
"""Об'єднує журнали всіх процесів logs/journal_*.csv в один, відсортований за часом.

Формат кожного журналу (узгоджено з Фронт-1, клас Journal у common/):
    time_iso,pid,role,client_id,req_id_or_evt,op,result
Час — ISO 8601 з мілісекундами в одному часовому поясі, тому рядки можна сортувати як текст.

Використання:
    python3 tests/tools/merge_journals.py [каталог_логів] [-o вихід.csv] [--client B] [--op PROBE]
За замовчуванням: logs/ → logs/journal_merged.csv
"""
import argparse
import csv
import glob
import os
import sys

FIELDS = ["time_iso", "pid", "role", "client_id", "req_id_or_evt", "op", "result"]


def main():
    ap = argparse.ArgumentParser(description="Об'єднати журнали IdeaBoard за часом")
    ap.add_argument("logdir", nargs="?", default="logs")
    ap.add_argument("-o", "--out", default=None)
    ap.add_argument("--client", help="лише рядки цього client_id (напр. B для T5)")
    ap.add_argument("--op", help="лише цю операцію (напр. PROBE для T1)")
    a = ap.parse_args()

    files = sorted(glob.glob(os.path.join(a.logdir, "journal_*.csv")))
    files = [f for f in files if not f.endswith("journal_merged.csv")]
    if not files:
        sys.exit(f"Немає файлів {a.logdir}/journal_*.csv")

    rows = []
    for fn in files:
        with open(fn, newline="", encoding="utf-8") as fh:
            for rec in csv.reader(fh):
                if not rec or rec[0] == "time_iso":  # пропустити заголовок
                    continue
                if len(rec) < len(FIELDS):
                    print(f"Увага: {fn}: неповний рядок {rec}", file=sys.stderr)
                    rec += [""] * (len(FIELDS) - len(rec))
                rows.append(rec[: len(FIELDS)] + [os.path.basename(fn)])

    if a.client:
        rows = [r for r in rows if r[3] == a.client]
    if a.op:
        rows = [r for r in rows if r[5] == a.op]
    rows.sort(key=lambda r: r[0])  # стабільне сортування за часом

    out = a.out or os.path.join(a.logdir, "journal_merged.csv")
    with open(out, "w", newline="", encoding="utf-8") as fh:
        w = csv.writer(fh)
        w.writerow(FIELDS + ["source_file"])
        w.writerows(rows)
    pids = sorted({(r[2], r[1]) for r in rows})
    print(f"{len(rows)} рядків з {len(files)} файлів → {out}")
    print("Ролі та PID у журналах: " + ", ".join(f"{role}={pid}" for role, pid in pids))


if __name__ == "__main__":
    main()
