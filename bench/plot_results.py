#!/usr/bin/env python3
"""Wykres słupkowy: przepustowość serwera vs liczba wątków roboczych (dane z bench/run_wrk.sh).

Napisane z pomocą AI (Claude). Weryfikacja: uruchomione na wynikach z run_wrk.sh; wartości
na wykresie sprawdzone z summary.csv (średnie z przebiegów, słupki błędów = min/max).

Użycie:  python3 bench/plot_results.py [summary.csv] [wyjście.png]
Wymaga:  pip install matplotlib
"""
import csv
import statistics
import sys
from collections import defaultdict
from pathlib import Path

import matplotlib

matplotlib.use("Agg")  # bez okna: renderowanie do pliku
import matplotlib.pyplot as plt  # noqa: E402

ROOT = Path(__file__).resolve().parent.parent
src = Path(sys.argv[1]) if len(sys.argv) > 1 else ROOT / "bench/results/summary.csv"
dst = Path(sys.argv[2]) if len(sys.argv) > 2 else ROOT / "docs/performance.png"

rps = defaultdict(list)
p99 = defaultdict(list)
with src.open() as f:
    for row in csv.DictReader(f):
        if row["errors"] != "none":
            sys.exit(f"przebieg z błędami wrk ({row}); wykres nie powinien ich ukrywać")
        w = int(row["workers"])
        rps[w].append(float(row["requests_per_sec"]))
        p99[w].append(float(row["p99_ms"]))

workers = sorted(rps)
mean_rps = [statistics.mean(rps[w]) for w in workers]
lo = [mean_rps[i] - min(rps[w]) for i, w in enumerate(workers)]
hi = [max(rps[w]) - mean_rps[i] for i, w in enumerate(workers)]

fig, ax = plt.subplots(figsize=(7.5, 4.6), dpi=160)
x = range(len(workers))
bars = ax.bar(x, [m / 1000 for m in mean_rps], width=0.55, color="#3b6fb6",
              yerr=[[v / 1000 for v in lo], [v / 1000 for v in hi]], capsize=5,
              error_kw={"ecolor": "#222", "lw": 1.2})
for i, w in enumerate(workers):  # pojedyncze przebiegi
    ax.scatter([i] * len(rps[w]), [v / 1000 for v in rps[w]], color="white", edgecolor="#222",
               s=22, zorder=3, linewidths=1)
for i, b in enumerate(bars):
    w = workers[i]
    ax.text(b.get_x() + b.get_width() / 2, b.get_height() * 0.5,
            f"{mean_rps[i] / 1000:.0f}k req/s\np99 {statistics.mean(p99[w]):.2f} ms",
            ha="center", va="center", color="white", fontsize=10, fontweight="bold")

ax.set_xticks(list(x))
ax.set_xticklabels([f"{w} worker{'s' if w > 1 else ''}" for w in workers])
ax.set_ylabel("Throughput [tys. żądań/s]")
ax.set_ylim(0, max(max(v) for v in rps.values()) / 1000 * 1.18)
ax.set_title("httpd: throughput vs. liczba wątków roboczych", fontsize=12, fontweight="bold", loc="left", pad=22)
ax.text(0, 1.025, "Apple M5, macOS, loopback, wrk na tej samej maszynie (4 wątki, 64 połączenia keep-alive)",
        transform=ax.transAxes, fontsize=8, color="#555")
ax.spines[["top", "right"]].set_visible(False)
ax.grid(axis="y", alpha=0.25)
ax.set_axisbelow(True)
fig.text(0.01, 0.045, "Nie jest to krzywa skalowania serwera: wynik ogranicza najpewniej ścieżka loopback jądra macOS (patrz README).",
         fontsize=7.5, color="#444")
fig.text(0.01, 0.012, "słupek = średnia z 3 przebiegów po 10 s; wąsy = min/max; kółka = pojedyncze przebiegi",
         fontsize=7, color="#666")
fig.tight_layout(rect=(0, 0.07, 1, 1))

dst.parent.mkdir(parents=True, exist_ok=True)
fig.savefig(dst)
print(f"zapisano {dst}")
print("workers  mean_rps   p99_ms(mean)")
for i, w in enumerate(workers):
    print(f"{w:>7}  {mean_rps[i]:>9.0f}  {statistics.mean(p99[w]):.3f}")
