#!/usr/bin/env bash
# Benchmark end-to-end: uruchamia serwer (Release) i obciąża go wrk dla różnej liczby
# wątków roboczych serwera, przy STAŁEJ liczbie połączeń keep-alive i wątków wrk.
#
# Napisane z pomocą AI (Claude). Weryfikacja: uruchomione na macOS; sprawdza, że wrk nie
# zgłosił błędów gniazd ani odpowiedzi non-2xx, a serwer kończy się czysto po SIGINT.
#
# Użycie:   bench/run_wrk.sh
# Zmienne:  WORKERS_LIST="1 2 4"  WRK_THREADS=4  CONNECTIONS=64  DURATION=10s  RUNS=3
#           WARMUP=3s  PORT=18080
# Wynik:    bench/results/{environment.txt, wrk_w<N>_run<K>.txt, summary.csv}  (ignorowane przez git)
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
OUT="$ROOT/bench/results"
BUILD="$ROOT/build-release"

WORKERS_LIST="${WORKERS_LIST:-1 2 4}"
WRK_THREADS="${WRK_THREADS:-4}"
CONNECTIONS="${CONNECTIONS:-64}"
DURATION="${DURATION:-10s}"
RUNS="${RUNS:-3}"
WARMUP="${WARMUP:-3s}"
PORT="${PORT:-18080}"
URL="http://127.0.0.1:${PORT}/"

command -v wrk >/dev/null || { echo "brak wrk (macOS: brew install wrk)" >&2; exit 1; }
command -v curl >/dev/null || { echo "brak curl" >&2; exit 1; }

echo "==> build (Release, bez testów)"
cmake -S "$ROOT" -B "$BUILD" -DCMAKE_BUILD_TYPE=Release -DHTTPD_BUILD_TESTS=OFF >/dev/null
cmake --build "$BUILD" --target httpd >/dev/null
BIN="$BUILD/httpd"

mkdir -p "$OUT"
rm -f "$OUT"/wrk_w*_run*.txt "$OUT/summary.csv"

{
    echo "date:         $(date -u +%Y-%m-%dT%H:%M:%SZ)"
    echo "commit:       $(git -C "$ROOT" rev-parse --short HEAD)"
    echo "os:           $(uname -srm)"
    echo "cpu:          $(sysctl -n machdep.cpu.brand_string 2>/dev/null || grep -m1 'model name' /proc/cpuinfo 2>/dev/null | cut -d: -f2)"
    echo "logical_cpus: $(sysctl -n hw.ncpu 2>/dev/null || nproc)"
    echo "wrk:          $(wrk --version 2>&1 | head -1)"
    echo "compiler:     $(${CXX:-c++} --version | head -1)"
    echo "build:        Release"
    echo "wrk_threads=$WRK_THREADS connections=$CONNECTIONS duration=$DURATION runs=$RUNS warmup=$WARMUP"
    echo "workers_list: $WORKERS_LIST"
} > "$OUT/environment.txt"

SERVER_PID=""
cleanup() { [[ -n "$SERVER_PID" ]] && kill -INT "$SERVER_PID" 2>/dev/null || true; }
trap cleanup EXIT

echo "workers,run,requests_per_sec,p99_ms,errors" > "$OUT/summary.csv"

for w in $WORKERS_LIST; do
    echo "==> serwer: $w worker(ów)"
    "$BIN" --bind 127.0.0.1 --port "$PORT" --workers "$w" >"$OUT/server_w${w}.log" 2>&1 &
    SERVER_PID=$!

    for _ in $(seq 1 50); do
        curl -s --max-time 1 -o /dev/null "$URL" && break
        sleep 0.1
    done
    curl -s --max-time 1 -o /dev/null "$URL" || { echo "serwer nie odpowiada" >&2; exit 1; }

    wrk -t"$WRK_THREADS" -c"$CONNECTIONS" -d"$WARMUP" "$URL" >/dev/null  # rozgrzewka (bez pomiaru)

    for run in $(seq 1 "$RUNS"); do
        f="$OUT/wrk_w${w}_run${run}.txt"
        wrk -t"$WRK_THREADS" -c"$CONNECTIONS" -d"$DURATION" --latency "$URL" > "$f"

        rps=$(awk '/Requests\/sec:/ {print $2}' "$f")
        # p99 w ms: wrk podaje us/ms/s (kolejność sprawdzania ma znaczenie: "ms" kończy się na "s")
        p99=$(awk '/^ +99%/ {v=$2;
                  if (v ~ /us$/) {sub(/us$/,"",v); print v/1000}
                  else if (v ~ /ms$/) {sub(/ms$/,"",v); print v}
                  else if (v ~ /s$/) {sub(/s$/,"",v); print v*1000}}' "$f")
        err="none"
        grep -q "Socket errors" "$f" && err="socket_errors"
        grep -q "Non-2xx" "$f" && err="non_2xx"

        echo "$w,$run,$rps,$p99,$err" >> "$OUT/summary.csv"
        printf "    run %s: %12s req/s   p99 %8s ms   errors=%s\n" "$run" "$rps" "$p99" "$err"
    done

    kill -INT "$SERVER_PID"
    wait "$SERVER_PID" && echo "    serwer zakończony czysto (exit 0)" || { echo "serwer nie zakończył się czysto" >&2; exit 1; }
    SERVER_PID=""
done

echo "==> gotowe: $OUT/summary.csv"
if grep -qE ",(socket_errors|non_2xx)$" "$OUT/summary.csv"; then
    echo "UWAGA: wrk zgłosił błędy w części przebiegów, wyniki do weryfikacji" >&2
fi
