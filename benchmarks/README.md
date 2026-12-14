# BC-250 Qwen4 trials, 14 December 2026

**Outcome (14 December, 08:00):** topk and cache64 passed every gate and were promoted together. The production tree `../q36` is now on branch `bc250/qwen4-daily` (617d0b5 = 6c9ff78 + topk + cache). `daily/` is a detached worktree at the same commit, and its verified binaries were copied into production. Results are in [the ledger](../LEDGER-speedups-20261214.md).

Each other directory here is a separate Git worktree directly based on `6c9ff78`. [Experimental diffs](../patches/experimental/) apply individually to that base.

| Directory | Branch under bc250/ | Commit | Scope |
|---|---|---|---|
| engine | qwen4-speedups | 8c6fbbf | Time synchronous PLE gathers, in microseconds, with Q36_Q4_PROFILE_PLE=1 |
| overlap | qwen4-overlap | 35256d2 | Let a single plain step use the existing reader when MTP is loaded |
| cache | qwen4-cache | 73f2fa2 | Q36_QWEN4_ENGRAM_CACHE_MB accepts 0 (default), 64, 128 or 256 |
| topk | qwen4-topk | 4f94c3e | Q36_VK_SAMPLE_TOPK=1 opts into Vulkan top-k for Qwen4 |

## Checks completed

[Logs](logs/) are named by commit. Each successful build used `nice -n 15 make -j2 vulkan-bc250`, with `GLSLC` set by [build.sh](build.sh) to reuse all 303 unchanged SPIR-V files from the clean base. Their bytes were compared after the builds. The additional shader was compiled locally and passed `spirv-val --target-env vulkan1.1`. A fresh compile of the unchanged quant_matmul_tile_fma shader hit the extra 1.2 GiB build margin while Stock was resident. The earlier initial build stopped on one nonpositive PPT sample. The build wrapper now applies the board's three-zero policy and immediate 200 W limit. Neither interrupted build produced benchmark data.

All four builds passed model-free `make test-qwen4` and `tests/test_sampling`. The CPU-only mode of `topk/tests/test_sample_topk` checked 384 token and RNG results against full-vocabulary sampling. This uses independently sorted host pairs. [A separate CPU simulation](logs/shader-simulation.log) translated the shader's lanes between barriers into loops. All 75 cases matched stable host sorting, including signed zeros, subnormals, ties, exclusions and nonfinite flags. Only `--vulkan` tests the actual reduction, including propagation of invalid-input flags. [Capacity test](cache-capacity.c) uses synthetic row bytes and deliberately immediate reads after insertions. Its counters cannot estimate model hit rates.

## Running with the host devices

Use the board user's session with the render node, system and user buses, kernel journal and local API accessible. From `~/board_work/llm` run one command at a time. The following thermal command restarts Stock. It optionally runs a guarded ceiling check only after the mixed soak passes, peak GPU VRM is below 75 °C and no VRM fields are missing.

```bash
python3 -B speedups/board.py thermal --check-2000
```

The runner requires the original daily profile, CPU fence, both VRMs and an initially verified ceiling. It uses `soak.py` with a cold needle, then `at-ceiling.sh 2000 -- ...` for a temporary test when eligible. Each independent successful benchmark restores Stock. After any stop, inspect the logs and check the governor and service before continuing. The runner leaves failed experiments stopped. The internal `upper` and `client` actions are only for its own subprocesses.

```bash
python3 -B speedups/board.py quick control
```

Pass that command's printed directory as `--reference` to `quick router`, `quick gemm64`, `quick delta` and `quick profile`. Run `quick gemm32` only if 64 helps. Each invocation gets a fresh process for every CLI prompt and benchmark. The two historical greedy byte checks precede timed measurements. Profile runs disable plain overlap and log elapsed time for the entire 16- or 32-row worker group. This includes scheduling and dequantization. Keep these instrumented runs separate from speed comparisons.

```bash
python3 -B speedups/board.py long control
```

Use that new directory as `--reference` to `long overlap`, `long cache64`, `long cache128`, `long cache256` and `long topk` separately. Each long trial includes the 64K allocation gate, full frontier logits at 2K/4K/8K/16K, plain and MTP story runs, and localhost server tests. Cache trials also run separate code and mixed prompts with counters emitted at teardown. The harness charges the full cache budget at startup. The top-k trial adds the shader test and sampled sweeps. Engine defaults at 0.7 use top-p 0.95, while temp-test.py uses 0.8. Compare each only to its matching control. The per-process sensor CSV summary reports peak (minimum for available RAM), then the median of the last minute of logged rows. Read actual load intervals separately if shutdown or idle time is significant.

Before promotion, repeat matched controls and candidates in alternating order. Inspect code, reasoning, tool and sampled output, failed checks, long-context RAM and kernel logs. Verify short CPU/GPU top-1 through top-64 parity and the CPU reference requirements in [SPEEDUP.md](../q36/SPEEDUP.md). The runner does not perform llama.cpp parity, automatically accept results or modify the service. A repeatable gain above 1.5% and adequate memory headroom are mandatory. Only then consider integrating the winner, updating the launcher's memory model and tests, and running the final Stock soak, arithmetic replays and Huihui checks.

## What the 14 December runs changed in this harness

- **Text references.** Greedy text is compared with 1,850 MHz references made with the runner's own flags (`tune-*-brdflags1850-text*`). The earlier references used CLI defaults, and `-ctk`/`-ctv`/`--prefill-chunk` change greedy text.
- **Server session names.** Server sessions are named `server-<mode>`, so they no longer collide with the sampled `opportunistic` bench.
- **Seeded replies only.** Server parity compares seeded replies only. `temp-test.py` sends seed 0 for its first request, and q36-server treats 0 as random, so that reply differed even between two control runs.
- **`daily` choice.** `daily` runs this worktree with both promoted settings.
- **Memory gate.** The gate takes the cache size from each run's environment, because `serve.py` now counts the daily 64 MB cache.
