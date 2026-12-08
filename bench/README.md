# bench/

- `run_wrk.sh` - benchmark end-to-end: buduje serwer (Release), uruchamia go dla 1/2/4 workerów
  i obciąża `wrk` (stała liczba połączeń keep-alive). Wyniki: `bench/results/` (ignorowane przez git).
- `plot_results.py` - wykres słupkowy z `bench/results/summary.csv` -> `docs/performance.png`.
- `parser_bench.cpp` - mikrobenchmark samego parsera (Google Benchmark, build Release
  z `-DHTTPD_BUILD_BENCH=ON`).

```
bench/run_wrk.sh && python3 bench/plot_results.py
```
