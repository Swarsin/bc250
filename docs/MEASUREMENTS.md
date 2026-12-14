# Qwen4 client measurements on the BC-250

Single local session, greedy generation, no thinking, two helper threads and a 1,175 MHz governor ceiling. Each mixed test has two rounds after one arithmetic warm-up. Client rate estimates use completion tokens after the first divided by elapsed time after the first visible text. This includes client and network overhead. Service start and model load are excluded.

| Weights · context · prompt chunk | Median generation (tokens/s) | Median short TTFT (s) | Warm lookup TTFT (s) | Second round total (s) |
|---|---:|---:|---:|---:|
| [Stock · 8K · 256](runs/plain8k.jsonl) | 52.22 | 0.38 | 2.07 | 11.11 |
| [Stock · 8K · 256 · MTP](runs/mtp8k.jsonl) | 48.38 | 0.41 | 2.19 | 13.05 |
| [Stock · 8K · 512](runs/plain512.jsonl) | 52.52 | 0.36 | 2.22 | 11.31 |
| [Huihui · 32K · 256](runs/huihui32.jsonl) | 51.89 | 0.37 | 2.07 | 11.20 |
| [Huihui · 32K · 512 · 8 threads · MTP, unpatched](runs/huihui32-mtp-t8-c512.jsonl) | 61.45 | 0.36 | 2.00 | 9.88 |
| [Huihui · 32K · 512 · 8 threads · MTP, EOS fix](runs/mtpfix-t8-c512.jsonl) **daily** | 61.30 | 0.36 | 2.00 | 9.89 |

The unpatched MTP row hides a fault the four short prompts rarely trigger. On a 3,130-token prompt [it spent 8.4 s generating five tokens](runs/huihui32-mtp-t8-c512-replay.jsonl), because a drafted end-of-sequence token forced a full re-prefill. The [patched build](runs/mtpfix-t8-c512-replay.jsonl) took 8.46 s for the same request and 0.25 s for the cached follow-up, the same as plain decoding. MTP is only used for requests without tools. Pi's coding requests decode as plain.

TTFT means time to first visible text. The four prompts cover code, email, explanation and record lookup. Some outputs end at the 128-token cap. Different answers can have different lengths. The variant comparison is indicative only. [Prompts and measurement code](compare.py).

| Server run | Peak GPU edge °C | Peak CPU °C | Peak NVMe °C | Peak sampled PPT W | Min available GiB |
|---|---:|---:|---:|---:|---:|
| [20261213-231145-plain-8192-256](runs/20261213-231145-plain-8192-256.csv) | 53.00 | 51.38 | 54.85 | 94.73 | 2.99 |
| [20261213-231255-mtp-8192-256](runs/20261213-231255-mtp-8192-256.csv) | 55.00 | 53.75 | 56.85 | 95.49 | 2.58 |
| [20261213-231437-plain-8192-512](runs/20261213-231437-plain-8192-512.csv) | 54.00 | 52.00 | 55.85 | 91.76 | 3.02 |
| [20261213-231558-plain-16384-256](runs/20261213-231558-plain-16384-256.csv) | 54.00 | 53.62 | 55.85 | 96.98 | 2.76 |
| [20261213-232041-stock-plain-32768-256](runs/20261213-232041-stock-plain-32768-256.csv) | 55.00 | 54.12 | 55.85 | 96.84 | 2.79 |
| [20261213-232423-huihui-plain-32768-256](runs/20261213-232423-huihui-plain-32768-256.csv) | 56.00 | 55.88 | 55.85 | 97.80 | 2.69 |
| [20261213-234935-huihui-mtp-32768-512-t8](runs/20261213-234935-huihui-mtp-32768-512-t8.csv) unpatched | 56.00 | 55.38 | 57.85 | 94.34 | 2.35 |
| [20261213-235543-huihui-mtp-32768-512-t8](runs/20261213-235543-huihui-mtp-32768-512-t8.csv) EOS fix | 54.00 | 53.00 | 56.85 | 93.63 | 2.21 |

Sensor summaries are snapshots at report generation. PPT is a board sensor reading. Clock telemetry is unreliable, so only the verified governor ceiling is reported. Long-duration stability and 32K-length retrieval have not been established.

## Engine-only benchmarks • 13 December 2026, 23:34–23:49

`q36-bench`, Huihui weights, 1,175 MHz ceiling, story prompt unless stated, 128 greedy tokens after warm-up. Runs through [tune-bench.py](tune-bench.py), which applies the service's guard limits. Raw CSV, logs and sensor samples are in `runs/tune-*`. Single runs, so differences of about 1% are noise.

| Setting | Filled context | Prefill t/s | Decode t/s |
|---|---:|---:|---:|
| 2 threads, 256 chunk (old service) | 2,048 | 378.37 | 50.29 |
| 8 threads, 256 chunk | 2,048 | 391.56 | 52.24 |
| 12 threads, 256 chunk | 2,048 | 392.88 | 52.28 |
| 8 threads, 512 chunk | 512 | 390.12 | 54.52 |
| 8 threads, 512 chunk | 4,096 | 386.25 | 52.22 |
| 8 threads, 512 chunk, MTP | 1,024 / 2,048 / 4,096 | 369–375 | 65.53 / 61.10 / 62.56 |
| 8 threads, 512 chunk, lookup prompt | 640 | 389.72 | 54.41 |
| Same, MTP (74% of drafts accepted) | 640 | 374.06 | 58.37 |

Prefill-only sweeps from 2K to 8K measured 364–388 t/s with 256 chunks and 383–386 t/s with 512. Qwen4 caps the chunk at 512. A request for 1024 silently runs 512.

The GPU activity counter in gpu_metrics read 98–99% throughout prefill and decode. Kernel profiling put GPU work at about 16 ms of each 18.4 ms decode step. Decode and prefill are limited by GPU throughput at the current clock ceiling. More helper threads only shorten the 16 lookup-table reads per token. The clock sensors remain unreliable.

## Clock, context and variant tests • 14 December 2026, 00:20–01:50

All runs use stock weights unless stated, 8 helper threads, 512-token chunks, q8_0 keys and q4_0 values, and greedy decoding. Raw data is in `runs/tune-*`, `runs/needle-*`, `runs/vs-*` and `runs/temp-*`. The full record and every decision are in [the ledger](LEDGER-20261214.md). Single runs, so differences of about 1% are noise.

### GPU clock ladder

These are live governor ceilings on the governor's existing voltage curve. No voltage, firmware or boot setting was changed. Each rung ran `q36-bench` plain and MTP at 2K and 4K, plus two text checks compared byte for byte with the 1,175 MHz output. Peaks are over about three minutes per rung.

| Ceiling MHz | Prefill 2K / 4K | Plain decode 2K / 4K | MTP decode 2K / 4K | Text same as 1,175 | Peak GPU / CPU / NVMe °C | Peak PPT W |
|---:|---|---|---|---|---|---:|
| 1,175 | 409 / 386 | 52.41 / 52.29 | 60.94 / 62.30 | yes | 56 / 56.0 / 62.9 | 97.4 |
| 1,500 | 512 / 483 | 62.00 / 61.80 | 74.14 / 76.22 | yes | 63 / 63.2 / 61.9 | 119.5 |
| 1,700 | 570 / 539 | 66.45 / 66.30 | 81.28 / 83.26 | yes | 67 / 67.0 / 60.9 | 143.1 |
| **1,850 daily** | 614 / 580 | 69.49 / 69.20 | 86.09 / 88.32 | yes | 70 / 69.4 / 60.9 | 152.7 |
| 2,000 | 657 / 621 | 72.27 / 72.06 | 90.33 / 92.65 | yes | 74 / 73.4 / 59.9 | 165.5 |

The kernel logged no GPU, memory or machine-check message at any rung. Speed scales with clock. Decode per peak watt is best at 1,175–1,500 MHz (about 0.64 MTP tok/s per W) and falls to 0.58 at 1,850 and 0.56 at 2,000. Huihui at 1,850 measured 68.40 / 68.10 plain and 84.93 / 87.12 MTP, within 1.5% of stock.

Qwen3.6 Q2 at 2,000 MHz, 2K filled, MTP draft 8 (the community setting): **175.86 tok/s** decode with 1,024 chunks (prefill 1,072.96), 174.36 with 128 chunks, 94.23 plain. The community reference is 179.84.

### Context length at 1,850 MHz

From `q36-bench` on a generated maintenance-log haystack. "Filled" is the context already in the cache when the 128 decode tokens run.

| Filled | Plain prefill | Plain decode | MTP prefill | MTP decode |
|---:|---:|---:|---:|---:|
| 2,048 | 599.20 | 68.75 | 571.57 | 76.38 (cold) |
| 4,096 | 577.10 | 68.73 | 554.14 | 81.24 |
| 8,192 | 582.96 | 67.73 | 557.40 | 80.60 |
| 16,384 | 573.62 | 66.56 | 552.34 | 80.06 |
| 32,768 | 548.52 | 64.95 | 522.02 | 78.00 |
| 65,536 | 483.18 | 62.21 | 454.45 | 70.31 |
| 131,072 | 388.50 | 55.90 | not run | not run |

| Allocation | Context buffers | Lowest free RAM while filling |
|---|---:|---:|
| 32K, q8_0/q4_0 | 705.53 MiB | |
| 64K, q8_0/q4_0 | 1,005.53 MiB | 1.38 GiB with MTP (bench); 1.56 GiB after a 63K request (server) |
| 128K, q8_0/q4_0 | 1,665.02 MiB | 1.59 GiB steady, 1.007 GiB brief dip, plain (bench) |
| 128K, q4_0/q4_0 | 1,345.02 MiB | 1.98 GiB plain (server); MTP crossed the 1 GiB stop at about 119K |

The allocation size does not change decode speed. Warmed MTP at 2K/4K measured 81.86 / 81.34 with a 32K allocation and 82.04 / 81.80 with 128K.

### Retrieval

Three of twelve planted launch codes were requested per question, at different depths. Each document was asked two separate questions. Both questions reprocess the document, because Qwen4's recurrent state cannot be rewound to the end of the document.

| Server profile | Prompt tokens | Correct | First text | Decode tok/s |
|---|---:|---|---:|---:|
| Stock, MTP, 64K | 31,053 | 6 / 6 | 57.1 s | 85.18 / 82.37 |
| Stock, MTP, 64K | 62,902 | 6 / 6 | 126.2 s | 79.61 / 77.35 |
| Huihui, MTP, 64K | 31,053 | 6 / 6 | 57.1 s | 85.16 / 85.36 |
| Stock, plain, 128K, q4_0/q4_0 | 124,170 | 6 / 6 | 283.0 s | 56.25 / 56.37 |

The disk KV cache stored and found checkpoints in its own 0700 directory per variant. Huihui did not hit stock's file for the same text. A hit still took 56 s for 30,720 tokens, the same as a cold prefill, because q36 saves Qwen4 checkpoints as token IDs and replays them.

### Variants, tools and temperature (MTP, 64K, 1,850 MHz)

| Test | Stock | Huihui |
|---|---|---|
| Chat median decode, 9 replies | 88.24 tok/s | 88.30 tok/s |
| Median first text | 0.26 s | 0.26 s |
| Python function parses | yes | yes |
| Two read-tool questions and a no-tool question | all correct, bare prompt | all correct with the Pi instruction; without it, placeholders and an invented version |

At temperature 0.7 (top_p 0.8, top_k 20) the median over 10 replies was 45.15 tok/s, or 56.98 with `--mtp-opportunistic`. Greedy decoding of the same prompts gave 80.78. Sampling copies the full-vocabulary logits to the CPU for every token.

## 14 December 2026, 03:09 onwards — offline checks

The [03:04 Stock trace](runs/20261214-030457-stock-mtp-65536-512-t8.csv) has **no inference soak in these windows**. Each cell shows the peak and final-minute median of CSV rows. Available memory uses the minimum and final-minute median. The guard caches VRM reads for two seconds. The CSV's idle logging interval is longer.

| Local interval | GPU VRM °C | CPU VRM °C | GPU °C | CPU °C | NVMe °C | PPT W | Available GiB | Blank VRM rows |
|---|---|---|---|---|---|---|---|---|
| 03:06–03:09, idle | 38 / 37 | 35 / 35 | 42 / 42 | 48.63 / 42.88 | 50.85 / 48.85 | 48.02 / 41.64 | 2.337 / 2.401 | 0/40 |
| 03:09–03:21, builds and tests | 39 / 38 | 37 / 35 | 45 / 42 | 54.75 / 44.75 | 49.85 / 49.85 | 56.88 / 41.20 | 1.215 / 2.635 | 0/158 |

The faster build monitor saw 1.16 GiB available and stopped the shader rebuild at its 1.2 GiB margin. Under-load VRM temperatures at both ceilings remain unknown.

`filefrag -v` found **one extent** covering all 5,312,620 4 KiB blocks of the 21,760,487,616-byte Q8_0 file. Scheduler `none`, sysfs read-ahead 256 KiB. No block or btrfs changes. The three flag runs and PLE timing remain pending.

| Cache budget | Measured allocation in bytes including metadata | Q8_0 row capacity |
|---:|---:|---:|
| 64 MiB | 67,108,552 | 474,240 |
| 128 MiB | 134,216,908 | 948,504 |
| 256 MiB | 268,434,752 | 1,897,040 |

[Allocation test](speedups/logs/capacity.log) counts the requested allocation, excluding allocator and page rounding. Model hit rates and 64K RAM deltas remain unknown. The candidate shader uses at most 621,056 bytes of requested intermediate storage and reads back 160 bytes at k=20 or 512 at k=64. These are design sizes. The [compact host test](speedups/logs/compact.log) agreed on 384 tokens and RNG states. A [CPU simulation of the shader](speedups/check-shader.py) matched ordered IDs and logit bits across 75 cases. GPU equivalence remains untested.

## 14 December 2026, 03:35–07:50 — VRM load temperatures and speed-up trials

All runs used [speedups/board.py](speedups/README.md) on Stock at 64K MTP, with the service stopped for benchmarks, the fence at `0-5,8-15`, and one model process at a time. There were no kernel faults; the only drm notice also appears at boot. Every decision is in [the ledger](LEDGER-speedups-20261214.md).

### VRM and thermal check

Each cell shows the peak / final-minute median.

| Run | GPU VRM °C | CPU VRM °C | GPU °C | CPU °C | NVMe °C | PPT W | Min free GiB |
|---|---|---|---|---|---|---|---|
| [1,850 MHz, 5-minute mixed soak](runs/speed-20261214-033554-thermal-control) (34 cycles, 0 failed) | 58 / 51 | 46 / 44 | 71 / 59 | 70.25 / 63 | 52.85 / 51.85 | 144.7 / 94.9 | 1.84 |
| [1,850 MHz, 5-minute mixed soak](runs/speed-20261214-035044-thermal-control) (32 cycles, 0 failed) | 57 / 50 | 46 / 43 | 71 / 58 | 70.5 / 62.6 | 58.85 / 51.85 | 158.9 / 88.2 | 2.29 |
| 2,000 MHz, plain bench to 16K, 2.2 min | 66 / 63 | 50 / 49 | 78 / 75 | 77.9 / 76 | 58.85 / 51.85 | 169.5 / 146.7 | 2.76 |
| 2,000 MHz, MTP bench to 16K, 2.2 min | 66 / 65 | 51 / 50 | 79 / 77 | 78.6 / 77.4 | 56.85 / 51.85 | 168.7 / 147.8 | 2.31 |

At 2,000 MHz, prefill / decode was:
- plain: 656 / 72.6 tok/s at 2K and 625 / 69.9 at 16K;
- MTP: 629 / 90.4 at 2K, 592 / 92.5 at 4K and 596 / 90.6 at 16K.

That is about 4.5% faster decode than 1,850 MHz, and its greedy text matched 1,850 MHz byte for byte. VRMs are not the limit. Sustained 2,000 MHz holds the GPU edge and CPU within 1–2 °C of the 80 °C stop, so the daily ceiling stays at 1,850 MHz.

### Flags and PLE timing (quick runs to 4K)

[Control](runs/speed-20261214-040228-quick-control) prefill / decode:
- plain: 614.4 / 69.4 at 2K and 580.9 / 69.4 at 4K;
- MTP: 587.8 / 86.2 at 2K and 554.0 / 88.6 at 4K.

The router fast-prefill, MoE GEMM 64 and delta-column flags each stayed within ±0.5% of control, with identical text. MoE GEMM 32 was not run because 64 did not help. The synchronous PLE gather took a median 0.50 ms per 16-row step (mean 0.52, p95 0.60) and 0.83 ms per 32-row MTP verify (mean 0.88, p95 1.14).

### Engine candidates (long runs: 2K–16K with a 64K allocation, plus server sessions)

Each candidate is compared with the mean of three control runs, made in alternating order with the candidates. Control varied by at most 0.4% on prefill and greedy decode. All candidates passed:
- upstream GPU/CPU parity (16 threads, top-1 equal at every step);
- byte-identical greedy text and frontier logits;
- byte-identical seeded server replies.

The ranges are across three runs; the combined build ran once.

| Build | Prefill | Greedy decode | Sampled bench decode | Server temp 0.7 (standard / opportunistic) | Min free, 64K MTP server |
|---|---|---|---|---|---|
| Control | 553–614 tok/s | MTP 86.5–88.7, plain 67.4–69.8 | 43.9–44.9 | 45.8 / 57.5 | 2.55 GiB |
| GPU top-k sampling | ±0.3% | −0.5 to +0.2% | +47.6 to +49.4% | 69.3 (+51%) / 77.8 (+35%) | 2.61 GiB |
| 64 MB engram cache | +0.8 to +3.9% | MTP +2.5 to +3.7%, plain +1.6 to +1.9% | — | 51.3 (+12%) / 62.7 (+9%) | 2.53 GiB |
| 128 MB engram cache (1 run) | +0.8 to +3.9% | +1.9 to +4.2% | — | 51.3 | 2.54 GiB |
| PLE overlap with MTP (1 run) | −0.1% | −0.3 to −0.1% | — | 46.3 (+1%) | 2.65 GiB |
| [**Combined (daily)**](runs/speed-20261214-073341-long-daily) | +0.8 to +3.8% | MTP 89.0 / 91.8 / 91.9 / 89.5 at 2K–16K (+2.9 to +3.5%) | +51.6 to +53.5% | **69.4 (+52%) / 77.7 (+35%)** | 2.65 GiB |

- **Cache hit rates:** 97.7% in the story benchmarks, 91.3% on code, 99.6% on mixed chat, 58% in server chat and 34% with opportunistic MTP. 128 MB hit no more often than 64 MB.
- **256 MB cache:** refused by the memory gate. The desktop left 13.55 GiB at the previous step, and the gate needed 13.44 GiB.
- **Server temperature 0.7:** medians of 9 seeded replies at top_p 0.8 and top_k 20.
- **Peaks across all long runs:** GPU 73 °C, CPU 72.25 °C, GPU VRM 62 °C, CPU VRM 49 °C, NVMe 58.85 °C, PPT 157.6 W.

### Promotion checks on the daily build (07:55–08:15)

- **[15-minute Stock soak](runs/soak-promote-daily.jsonl):** 119 cycles. The 4 failed checks were all arithmetic. They are the same failures, with byte-identical answers, as the 25.7-minute soak on the old build at cycles 59, 100, 111 and 117 (two cut off by the 16-token cap, two model slips).
  - Matched cycle for cycle against that soak: every arithmetic, greedy chat and tool reply was identical. So was every temperature 0.7 reply except cycle 0, which sends seed 0 (random). 3/3 cold needles were correct.
  - Medians: greedy chat 84.95 tok/s (old build 81.64), temperature 0.7 70.43 (old 45.69).
  - Peaks: GPU 71 °C, CPU 70.25 °C, NVMe 55.85 °C, GPU VRM 59 °C, CPU VRM 47 °C, 153.8 W. Minimum free 2.01 GiB. No kernel messages.
- **Huihui on the same build:**
  - temperature 0.7 median 68.94 tok/s over 10 replies;
  - [2-minute soak](runs/soak-huihui-daily.jsonl): 15/15 arithmetic, greedy chat and sampled chat, and 1/1 needle;
  - [tool rounds with the Pi instruction](runs/huihui-daily-tools.jsonl): 5/5 correct.

  With the soak's bare system prompt, Huihui writes `[Tool results for call_0]` instead of calling the tool. That is byte-identical to its [reply on the old build](runs/huihui-tools.jsonl), so it is known model behaviour, not a regression.
