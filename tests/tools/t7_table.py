#!/usr/bin/env python3
"""Будує таблицю 19 з tests/t7/results.csv: для кожного N — медіана по повторах.

Використання: python3 tests/tools/t7_table.py tests/t7/results.csv [--last K]
  --last K — брати лише останні K прогонів для кожного N (якщо CSV містить старі запуски).
"""
import csv
import statistics
import sys


def main():
    if len(sys.argv) < 2:
        print(__doc__)
        sys.exit(2)
    path = sys.argv[1]
    last = int(sys.argv[sys.argv.index("--last") + 1]) if "--last" in sys.argv else 3
    rows = {}
    with open(path, newline="") as fh:
        for r in csv.DictReader(fh):
            rows.setdefault(int(r["N"]), []).append(r)

    def med(rs, key):
        vals = [float(r[key]) for r in rs if float(r[key]) >= 0]
        return statistics.median(vals) if vals else None

    def fmt(v, nd):
        return "—" if v is None else f"{v:.{nd}f}"

    print("Таблиця 19 – Результати досліду (медіана з повторів)\n")
    print("| N | S/E | T, с | RTT сер., мс | S/T, зап./с | CPU, мс | RAM, КБ | CPU, % | повторів |")
    print("|---|-----|------|--------------|-------------|---------|---------|--------|----------|")
    for n in sorted(rows):
        rs = rows[n][-last:]
        s = int(med(rs, "S"))
        e = int(med(rs, "E"))
        print(f"| {n} | {s}/{e} | {fmt(med(rs, 'T_s'), 3)} | {fmt(med(rs, 'rtt_avg_ms'), 3)} | "
              f"{fmt(med(rs, 'throughput_rps'), 1)} | {fmt(med(rs, 'cpu_ms'), 0)} | {fmt(med(rs, 'rss_kb'), 0)} | "
              f"{fmt(med(rs, 'cpu_pct'), 1)} | {len(rs)} |")
    print("\nCPU% = 100·ΔCPU/T. Точність ΔCPU з /proc/<pid>/stat — 1 такт (зазвичай 10 мс), "
          "тому для коротких серій CPU слід трактувати як оцінку.")


if __name__ == "__main__":
    main()
