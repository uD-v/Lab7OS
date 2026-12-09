#!/usr/bin/env bash
# Серія T7: N = 1, 5, 10, кожна по REPEATS разів. Перед КОЖНОЮ серією сервер
# перезапускається, щоб стан був однаковий (порада методички).
#
# Використання (з кореня репозиторію, після Release-збірки):
#   tests/tools/run_t7.sh "./build/server/server" ./build/loadtest/loadtest [порт] [повторів]
#
# Результат: tests/t7/results.csv (усі прогони), tests/t7/rtt_N<n>_rep<k>.csv,
#            tests/t7/environment.txt, tests/t7/table19.md (медіани).
set -u

SERVER_CMD=${1:?"вкажіть команду запуску сервера, напр. ./build/server/server"}
LOADTEST=${2:?"вкажіть шлях до loadtest"}
PORT=${3:-50707}
REPEATS=${4:-3}
OUT_DIR=tests/t7
mkdir -p "$OUT_DIR" logs

# --- середовище (для звіту)
{
  echo "Дата: $(date -Iseconds)"
  echo "ОС: $(uname -srmo)"
  grep -qi microsoft /proc/version && echo "Середовище: WSL2" || echo "Середовище: нативно або VM (уточніть вручну)"
  echo "CPU: $(grep -m1 'model name' /proc/cpuinfo | cut -d: -f2- | sed 's/^ //') ($(nproc) логічних ядер)"
  echo "RAM: $(awk '/MemTotal/ {printf "%.1f ГБ", $2/1024/1024}' /proc/meminfo)"
  echo "Компілятор: $(${CXX:-g++} --version | head -1)"
  echo "Тактів CPU за секунду (CLK_TCK): $(getconf CLK_TCK)"
} > "$OUT_DIR/environment.txt"
cat "$OUT_DIR/environment.txt"

port_listening() {   # чи слухає хтось порт (стан 0A = LISTEN у /proc/net/tcp)
  local hex
  hex=$(printf ':%04X' "$PORT")
  awk -v p="$hex" 'NR>1 && $2 ~ p"$" && $4=="0A" {f=1} END {exit !f}' /proc/net/tcp
}

if port_listening; then
  echo "Порт $PORT уже зайнятий — зупиніть інший сервер." >&2
  exit 1
fi

for N in 1 5 10; do
  for ((rep = 1; rep <= REPEATS; rep++)); do
    echo "=== N=$N, повтор $rep ==="
    # shellcheck disable=SC2086
    $SERVER_CMD --port "$PORT" > "logs/t7_server_N${N}_rep${rep}.log" 2>&1 &
    SPID=$!

    # Чекаємо, поки сервер почне слухати порт: подія + скінченний тайм-аут 10 с.
    for ((i = 0; i < 200; i++)); do
      port_listening && break
      kill -0 "$SPID" 2>/dev/null || break
      sleep 0.05
    done
    if ! port_listening; then
      echo "Сервер не стартував, див. logs/t7_server_N${N}_rep${rep}.log" >&2
      kill "$SPID" 2>/dev/null; wait "$SPID" 2>/dev/null
      exit 1
    fi

    "$LOADTEST" --port "$PORT" --clients "$N" --count 50 --server-pid "$SPID" \
                --out "$OUT_DIR/results.csv" --rtt-out "$OUT_DIR/rtt_N${N}_rep${rep}.csv" \
                --label "rep$rep"

    kill -TERM "$SPID" 2>/dev/null
    wait "$SPID" 2>/dev/null
    # Чекаємо, поки порт звільниться (скінченний тайм-аут 5 с).
    for ((i = 0; i < 100; i++)); do port_listening || break; sleep 0.05; done
  done
done

python3 "$(dirname "$0")/t7_table.py" "$OUT_DIR/results.csv" | tee "$OUT_DIR/table19.md"
