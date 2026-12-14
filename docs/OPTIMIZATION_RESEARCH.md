# BC-250 + Qwen4-35B-A3B: Comprehensive Optimization Research & Leads

**Date:** 14 December 2026  
**Target system:** AMD BC-250 (`gfx1013` / Cyan Skillfish, 40/40 CUs unlocked, 7/8 Zen 2 cores `0-5,8-15`, 14.84 GiB unified GDDR6, Kioxia NVMe on PCIe 2.0 ×2, CachyOS 7.3.8, Mesa/RADV 26.3.2, QuarkStar `q36` on local branch `bc250/qwen4-mtp-no-eos-draft`).  
**Current verified baseline:** 1,850 MHz daily ceiling, 64K MTP (`q8_0`/`q4_0`), **88.2–88.3 tok/s** chat decode (~69.5 plain), **614 tok/s** prefill (2K), **124K** plain recall (`q4_0`/`q4_0`, 56 tok/s), 25.7-min soak clean (peak 73 °C GPU, 160 W PPT).

This document compiles every credible optimization lead found across online research (community BC-250 work, ML inference literature, Vulkan/RADV engineering, and storage/OS tuning) **cross-checked directly against the local `q36` source code and this board's live configuration**. It is designed to sit alongside `PROGRESS.md`, `MEASUREMENTS.md`, and `DAILY.md` as a roadmap for further improvements.

---

## Executive Priority Matrix

> **Note on estimates:** All percentage/tok/s ranges below for unimplemented ideas are rough hypotheses, not measurements. Rows marked **Measured 14 Dec** were run on the board with [speedups/board.py](speedups/README.md) against control. See [MEASUREMENTS.md](MEASUREMENTS.md) and [the ledger](LEDGER-speedups-20261214.md).

| Priority | Lead | Hypothesized Impact (Unmeasured) | Effort / Risk | Affects |
|---|---|---|---|---|
| **P0 — Safety + Speed** | Measure VRM load temps via installed `bc250-vrm-dkms`; optionally test 2,000 MHz (already 960 mV) or careful GPU undervolt below 930/960 mV (with explicit user approval) | **Measured 14 Dec:** GPU VRM peaks at 58 °C at 1,850 MHz and 66 °C at 2,000 MHz, so VRMs are not the limit. At 2,000 MHz the GPU edge and CPU reach 79/78.6 °C, 1–2 °C under the stop. Daily stays 1,850 MHz. | Low–Med / Med (approval required for any voltage edit) | Decode, prefill, thermals |
| **P1 — Quick Engine Win** | Bounded in-RAM LRU cache for Qwen4 engram rows (replacing `RWF_DONTCACHE` on every read) | **Measured 14 Dec, promoted (64 MB):** 97.7% hit rate in benchmarks and 58% in server chat; +0.8–3.9% prefill, +1.6–3.9% decode, +12% at temperature 0.7; identical tokens | Low–Med / Low | Decode & prefill (both variants) |
| **P1 — Quick Engine Win** | Enable async PLE NVMe overlap (`q36_q4_gpu_first_layer`) even when `g->mtp` is allocated (and inside MTP verify) | **Measured 14 Dec, not adopted:** −0.3 to −0.1% in benchmarks, +1.0% at temperature 0.7. The synchronous gather is 0.50 ms per 16-row step and 0.83 ms per 32-row verify. | Low–Med / Low | Tool calling, MTP decode |
| **P1 — Quick Benchmark** | Benchmark `IQ4_NL` engram shard (11.5 GB vs 21.8 GB `Q8_0`) + NVMe/btrfs tuning (`read_ahead_kb`, `nodatacow`, `io_uring`) + untested `Q36_VK_*` flags | **Flags measured 14 Dec:** router, MoE GEMM 64 and delta-column are all within ±0.5% of control. The IQ4_NL shard and storage tuning are untested. | Low / Low (verify quality!) | Decode & prefill |
| **P2 — Major Engine Win** | **GPU-side top-k/top-p sampling shader** in `q36` | **Measured 14 Dec, promoted:** temperature 0.7 server decode 69.3 vs 45.8 tok/s (+51%), or 77.7 vs 57.5 with opportunistic MTP; identical seeded tokens | Med / Low | Non-greedy chat (`temp > 0`) |
| **P2 — Major Engine Win** | **True Qwen4 state checkpointing** (serialize PLE hist + GDN recurrent state + KV rows) | Avoids full re-prefill on 31K–124K reload/switch (currently 57–283 s) | Med / Low–Med | Long docs, multi-session, coding |
| **P2 — Major Decode Lead** | **Multi-step Qwen4 MTP (depth 3–4) + Suffix/Prompt-Lookup drafting + rewind-safe MTP with tools** | Breaks the depth-2 ceiling (`1.27×` today); tool support requires pre-commit boundary checks to avoid recurrent-state rewinds | Med–High / Low | All decode, especially coding |
| **P2 — Quality Breakthrough** | **REAP Expert-Pruned Qwen4-35B-A3B** (192 or 128 experts instead of 256) at **IQ3_S / IQ4_XS** | Escapes 2-bit (`UD-IQ2_XXS`) quality limits inside 14.84 GiB RAM | Unsupported by the current loader and router | Reasoning, math, tool reliability |
| **P3 — Speculative Frontier** | **DFlash2** (`unsloth/Qwen4-35B-A3B-GGUF` already ships `MTP/dflash-Qwen4-35B-A3B-*.gguf`; needs `q36` support) | Published single-stream Qwen MoE speedups of 2×–3.6× via parallel 4–16 token block-diffusion drafting | High / Med (needs `q36` DFlash support) | Single-stream decode |
| **P3 — Context / Memory** | Headless/TTY mode, aligned `q4_0/q4_0` KV shader path, **TurboQuant / PolarQuant** (2–3 bit KV) | Fits **128K + MTP** comfortably; pushes usable context toward **256K** | Low (headless) to High (TurboQuant) | Long-context capacity & speed |
| **P3 — Watch / Hardware** | Watch `Ninnix/q36` upstream + `OVERLKD`/`PreonStar` (`BCQ`); or add a 2nd BC-250 for `UD-Q4_K_M` | Upstream kernel wins for free; 2nd board unlocks full 4-bit resident quality | Low (watch) / Hardware cost | Speed & quality |

---

## 1. Hardware, Power, Cooling & Telemetry (BC-250 Specific)

### 1.1 Real VRM Telemetry via `bc250-vrm-dkms` *(Installed & Active)*
- **Status:** **`Hexxeh/bc250-vrm-dkms` v1.1.0** is now installed via DKMS (`bc250-vrm/1.1.0`) and integrated into `limits.json` (`vrm_max_c: 95`, hard cap `105`), `watch-cpu.py`, `gpu-check.py`, and `qwen status`. Idle VRM readings are 35 °C (CPU) / 37–38 °C (GPU) vs. hardware 125/140 °C warn/crit limits.
- **Open measurement:** VRM temperatures under sustained **1,850 MHz** (and optionally **2,000 MHz**) inference load have not been measured yet — run a brief load test and check peak `GPU_VRM_C` before pushing clocks further.
- **Also check:** `nct6687` (`force=true`) can expose fan RPM and fan curve control if fans are connected to board headers.

### 1.2 GPU Undervolting (Check Current Curve First!)
- **Actual current curve on this board** (`/etc/cyan-skillfish-governor-smu/config.toml`):
  - `1,500 MHz` → **900 mV**
  - `1,700 MHz` → **920 mV**
  - `1,850 MHz` → **930 mV**
  - `2,000 MHz` → **960 mV**
- **Important correction:** Because this governor config is already relatively aggressive (`930 mV` at 1,850 MHz and `960 mV` at 2,000 MHz), any true GPU undervolt means stepping **below** `930 mV` (at 1,850 MHz) or **below** `960 mV` (at 2,000 MHz) — do **not** apply generic community numbers like 960–1,000 mV at 1,850 MHz, which would *overvolt* it.
- **Hard guardrail:** Any voltage table change requires **explicit user approval**. Only adjust the **GPU plane**, in small steps (−10 to −15 mV), followed by a replay-verified correctness soak. **Never touch CPU VID** (core 3 is permanently fenced; CPU VID > 1.325 V can kill the board).

### 1.3 Backplate GDDR6 Cooling
- **BC-250 hardware quirk:** Half of the 16 GB GDDR6 memory chips sit on the **underside/backplate** with no temperature sensors. Because LLM decode is heavily GDDR6-bandwidth bound, the memory chips work continuously at high utilization.
- **Best practice:** Ensure thermal pads/putty make solid contact with the backplate and that there is modest cross-airflow over the back side of the board during sustained 1,850–2,000 MHz inference.

### 1.4 Headless / Text Console Mode (`multi-user.target` or stopping KDE)
- **Measured overhead:** KDE Plasma + KWin currently holds ~0.5–1.2 GiB of unified GDDR6 and contends for the graphics queue (since ACE compute queues aren't patched).
- **Benefit:** Running headless (or stopping the desktop session when using the BC-250 as a LAN server from your Mac) reclaims enough memory to run **128K context with MTP enabled** and eliminates display-compositor preemption jitter.

---

## 2. Storage, Engram/PLE I/O & Memory Subsystem *(Code-Verified Findings)*

### 2.1 Bounded engram cache

The separate engram FD already receives `POSIX_FADV_RANDOM` in `q36_qwen4_model.inc`. A one-byte probe selects `preadv2(RWF_DONTCACHE)` when supported. Otherwise the reader uses `pread` and may advise DONTNEED. Neither mechanism proves a physical NVMe transaction per row. A Q8_0 row has 136 bytes, and IQ4_NL has 72. Storage reads and page-cache behavior need independent evidence.

[Candidate 73f2fa2](patches/experimental/cache.patch) uses one fixed allocation per model with eight-way set-associative LRU and 64 lock stripes. Readers copy raw row bytes under the stripe lock, release it before I/O, and publish only complete reads. Zero is the default. Measured Q8_0 capacities including the metadata budget are 474,240 / 948,504 / 1,897,040 rows at 64 / 128 / 256 MiB. Hits, misses, signed Q8_0 bytes, collision eviction, concurrent access and failed reads were exercised on fixtures. **Board results (14 December):**
- **Hit rates:** 97.7% in plain and MTP benchmarks, 91.3% on code, 99.6% on mixed chat, about 58% in server chat and 34% with opportunistic MTP. 64 MB and 128 MB hit equally.
- **Speed against three alternating control runs:** prefill +3.3–3.9% at 2–4K, falling to +0.8–1.1% at 16K; decode +1.6–1.9% plain and +2.5–3.7% MTP; +12% at temperature 0.7.
- **Memory:** the 64K MTP server kept at least 2.53 GiB free.
- **256 MB:** does not fit beside the desktop; the gate refused it at under 13.44 GiB free.

64 MB is in the daily build.

### 2.2 PLE overlap

[Candidate 35256d2](patches/experimental/overlap.patch) removes the blanket MTP exclusion on single-token forwards. Upstream history available here does not document the reason for that exclusion. Layer zero's combined projection leaves the PLE slice unused. The reader stages its data privately, the caller waits before copying, and MTP history runs after the layer loop. This overlaps CPU command recording with reads. Whether GPU execution actually overlaps also depends on Vulkan submission timing.

The pair verifier calls the batched path with logits disabled. It snapshots the first token's PLE history, stages the second GDN state separately and commits one or two tokens. Its input occupies the last 8 KiB of each 64 KiB residual row. The single-row reader hardcodes 16 reads. Reusing it for 32 rows would need two independently strided copies, no interference with prefill, and a join on every error path. Leave this path unchanged until both acceptance and rejection can be checked byte for byte.

[Profiler 8c6fbbf](patches/experimental/engine.patch) measures wall time across the worker pool with plain overlap disabled. On the board, the synchronous PLE gather took a median 0.50 ms per 16-row step (p95 0.60) and 0.83 ms per 32-row MTP verify (p95 1.14). Disabling plain overlap cost 1.6–1.8% plain decode. The overlap candidate passed parity but gained only −0.3 to +1.0%, so it was not adopted.

### 2.3 `io_uring` Batched Reads vs. 16–32 Blocking `preadv2` Syscalls
- **What `q36` does right now:** Dispatches 16 (plain) or 32 (MTP) individual `preadv2(..., RWF_DONTCACHE)` syscalls across an 8-thread CPU pool.
- **Improvement:** On Linux 7.3 (`CachyOS`), submitting all 16–32 random NVMe reads in a **single `io_uring_enter()` batch** (optionally with `IOSQE_FIXED_FILE` and `O_DIRECT` aligned reads) lets the NVMe controller's deep hardware queue service all 16–32 random 4K reads concurrently in one round-trip with minimal thread wake/mutex overhead.

### 2.4 `IQ4_NL` Engram Shard + Local NVMe / `btrfs` Tuning
- **Half-size engram shard:** Qwen4 supports the **11.52 GB `IQ4_NL` engram shard** (`Q36_QWEN4_ENGRAM=...`, already coded in `q36_qwen4_gpu.inc:828`). It halves per-read bytes and doubles LRU/cache capacity — worth an A/B speed + quality benchmark against the 21.76 GB `Q8_0` shard.
- `filefrag -v` reports a single contiguous extent for the entire Q8_0 shard. The scheduler is `none` and `/sys/block/nvme0n1/queue/read_ahead_kb` reads 256 KiB. The separate FD already requests random access. There is no fragmentation evidence to justify a no-CoW copy, or timing evidence to justify a device-wide change. No settings changed.

---

## 3. Speculative Decoding & Multi-Token Prediction (Biggest Decode Multiplier)

Your own measurements prove why speculative decoding is the #1 lever on bandwidth-bound GDDR6:
- **Qwen3.6-35B-A3B @ 2,000 MHz:** 94.2 tok/s plain → **175.9 tok/s** with MTP depth 8 (**1.87×**).
- **Qwen4-35B-A3B @ 1,850 MHz:** 69.5 tok/s plain → **88.3 tok/s** with MTP depth 2 (**1.27×**).

### 3.1 Multi-Step Qwen4 MTP (Depth 3–4) + Batched Verify
- **Why Qwen4 stalls at 1.27× today:** `q36_q4_mtp_step()` (`q36.c:13655`) hardcodes a single draft step (`tokens[2] = {first, proposal}`), verifying only 2 tokens per forward pass.
- **High implementation cost.** The Qwen4 checkpoint has at most one next-token prediction layer. Chaining it would require evaluating whether successive draft hidden states remain useful. `q36_q4_mtp_step` builds a pair, `q36_q4_gpu_mtp_project_pair` projects two rows, and `q36_gpu_qwen4_delta_verify` and `q36_q4_gpu_verify_commit` support one rejection boundary. Longer blocks need prefix-specific GDN, convolution and PLE state, or replay of accepted prefixes, plus correct KV/index and draft frontiers. Each additional full GDN state bank costs about 60 MiB before history. EOS, tool and sampling boundaries must be enforced before commit. Depth 3–4 requires new validation and acceptance measurements.

### 3.2 Prompt-Lookup / Suffix Speculative Decoding (Zero Extra Weights!)
- **What it is:** Matching recent 2–5 token n-grams against the input prompt and generation history to propose multi-token continuations (used in vLLM, llama.cpp, and `q36`'s own `ink_dspark` path).
- **Why it's huge for your coding workflow:** When editing code, refactoring, answering questions about a long document, or generating JSON/tables, suffix/prompt-lookup often drafts 4–12 exact tokens with near-zero compute cost — and can be combined as a fallback/extension on top of Qwen4's native MTP head.

### 3.3 Enable MTP When Tool Schemas Are Attached (For Pi / Coding Agents)
- **Why `q36` disables it today (`q36_server.c:9432-9435`):** The server comment explicitly explains: *"Tool parsing can stop or change sampling inside a draft block. Rewinding that block otherwise rebuilds the entire recurrent state."* Because of that guard (`!j->req.has_tools`), Pi coding sessions decode as plain (~69 tok/s) even when writing long prose or code blocks.
- **What a real fix requires:** Not just removing `!j->req.has_tools` — the draft step would need pre-commit boundary and sampling-mode checks (rejecting any draft proposal that enters/exits tool syntax or changes greedy vs. payload sampling, similar to the EOS-draft fix) so it **never** triggers a post-commit `q36_session_rewind()`.

### 3.4 DFlash2 (Block Diffusion Speculative Decoding) — *State of the Art*
- **What it is:** Unlike sequential autoregressive MTP/EAGLE heads, **DFlash** uses a tiny non-causal block-diffusion draft model conditioned on the target model's hidden states to propose an **entire block of 4–16 tokens in a single parallel forward pass**, verified in parallel by the target LLM.
- **Weights already exist:** `unsloth/Qwen4-35B-A3B-GGUF` already publishes `MTP/dflash-Qwen4-35B-A3B-Q4_K_M.gguf` (240 MB) and `MTP/dflash-Qwen4-35B-A3B-Q8_0.gguf` (431 MB), converted from `RadixArk/Qwen4-35B-A3B-Dflash2`.
- **What's missing:** **`q36` engine support** for loading and running DFlash2 draft models (currently only supported in engines like SGLang / vLLM / llama.cpp-based DFlash forks). Single-stream (`concurrency = 1`) on a bandwidth-bound BC-250 is the ideal regime if `q36` adds support.

---

## 4. QuarkStar (`q36`) & Vulkan / RADV Kernel Optimizations

### 4.1 Sampled decoding

The historical 80.78 vs 45.15 tok/s gap is about 9.77 ms per emitted token. The earlier 7.7 ms estimate corresponds roughly to the plain vs sampled difference. These comparisons mix host readback, filtering and different use of speculation. No copy-only latency was measured. Positive top-k uses stable insertion into a bounded list in `q36_sample_top_p_min_p`, with ties favoring lower token IDs. The full download is 993,280 bytes.

[Candidate 4f94c3e](patches/experimental/topk.patch) reduces 256 entries per workgroup to k and repeats until one group remains. It preserves logit bits, breaks ties by ascending ID, excludes the requested ID, and propagates the session's nonfinite-input error. The unchanged CPU path handles temperature, min-p, top-p and RNG. Greedy, host-valid, penalized and unsupported cases retain their old paths. SPIR-V validation and CPU compact-list tests passed. **Board results (14 December):**
- **Correctness:** Vulkan pairs matched CPU sampling. Seeded server replies at temperature 0.7 were byte-identical to control.
- **Speed against three control runs:** the sampled benchmark decoded 47.6–49.4% faster, and server temperature 0.7 went from 45.8 to 69.3 tok/s. Greedy speed was unchanged.
- **Status:** promoted in `bc250/qwen4-daily`.

It only applies to requests with top_k between 1 and 64.

### 4.2 True Qwen4 checkpointing

**Substantial but localized work.** The Qwen4 disk and snapshot path in `q36.c` currently writes the token-only payload. At a full 65,536 rows with q8_0/q4_0 and pooled index enabled, the estimated serialized contents are about 724 MiB including MTP, before format overhead.

- Ten attention layers each need 544 key bytes and 288 value bytes per row plus `(3 + tokens/4) × 512` bytes of pooled index. This gives about 600 MiB. MTP adds a similar layer at its own cached frontier plus the hidden row.
- Thirty GDN layers need 60 MiB of state and 2.8125 MiB of convolution history. PLE history takes 288 KiB plus three IDs. Include the current logits, prefix tokens, logical positions and draft counters.
- Save only synchronized, committed state. Stream tensor slices to bound peak RAM. Version the payload and validate model, engram, variant, KV types, layout, sizes and integrity before restore. Preserve replay for old files. Check resumed logits and continuation across index boundaries, draft rejection, reload and variant switches. Disk-read latency has yet to be measured.

### 4.3 Aligned `q4_0/q4_0` KV Cache Shader Path (for 128K Context)
- **Code finding** (`q36_qwen4_gpu.inc:821-822`):
  ```c
  .aligned = g->qwen4 && e->cache_type_k == Q36_KV_CACHE_Q8_0 &&
             e->cache_type_v == Q36_KV_CACHE_Q4_0 && q36_gpu_inkling_tiled(0)
  ```
  The aligned BC-250 KV attention layout only activates for `q8_0/q4_0`, **not** `q4_0/q4_0` (which you use for 128K context!). Extending the aligned scale-packed layout to `q4_0/q4_0` would speed up 128K attention decode & prefill.

### 4.4 Flag reachability on the resident Qwen4 path

Source inspection suggested limited effect from all three switches. The 14 December A/B runs confirmed it: each stayed within ±0.5% of control on prefill and decode, with identical greedy output.

| Flag | Generic consumer in q36_vulkan.c | Resident Qwen4 batch path |
|---|---|---|
| Q36_VK_ROUTER_FAST_PREFILL | q36_gpu_router_topk_tensor | q36_q4_gpu_moe_batch dispatches router op 23 |
| Q36_VK_MOE_GEMM_MIN | q36_gpu_moe_ffn_f32_tensor | q36_q4_gpu_routed calls q36_gpu_qwen4_experts |
| Q36_VK_DELTA_COL_PREFILL | q36_gpu_delta_net_decode_from_tensor | q36_gpu_qwen4_delta or q36_gpu_qwen4_delta_verify |

The current service journal confirms the BC-250 fast path, subgroup 64 and graphics fallback. The graph and its fallback behavior should be checked against actual timings before adjusting any defaults.

### 4.5 Mesa RADV / ACO & Kernel Memory Tuning
- **Compiler & Wavefront:** RADV's ACO compiler on `gfx1013` supports `wave32` and `dot4` (`V_DOT4_I32_I8` / DP4a). Check `q36_vulkan.c` startup diagnostics to verify `have_int_dot`, `subgroup_size`, and `have_storage16`/`have_storage8` are all active on Mesa 26.3.2.
- **ACE Compute Queues (`DryhoppedIPA/bc250-gfx1013-fix`):** Kernel + Mesa patch exposing dedicated hardware ACE compute queues. Low raw tok/s gain (~0–5% single-stream), primarily useful if you keep KDE Plasma active and want zero UI stutter during inference.
- **CPU Governor & Memory:** Verify CPU governor is `schedutil`/`performance` during inference (to minimize engram-thread wakeup latency on the 7 good cores) and test Transparent Huge Pages (`always` vs `madvise`) for large Vulkan/GTT allocations to cut TLB misses across 10+ GiB of unified memory.

---

## 5. Model Compression, Pruning & Quantization Advances

### 5.1 REAP (Router-Weighted Expert Activation Pruning) — *Huge Quality-per-GB Unlock*
- **What it is:** REAP (*"REAP the Experts: Why Pruning Prevails for One-Shot MoE Compression"*) permanently prunes 25–50% of the lowest-saliency routed experts (weighted by router gate × activation norm) while keeping all shared experts intact.
- **Already exists for Qwen4-35B-A3B on Hugging Face!** Community repos like `tmiland/Qwen4-35B-A3B-REAP-GGUF` and `mchen04/Qwen4-35B-A3B-REAP192-8bit-MLX` prune Qwen4 from **256 routed experts → 192 or 128 experts**.
- **Unsupported in this build.** `q36_q4_config` reads `qwen4exp.expert_count`, then accepts only 256 for width 2048. The 512 option is specific to width 2560. Several tensor dimensions are derived from the count, but the eight-winner router in `vulkan/qwen4_ops.comp` reads all 256 lanes during normalization. Relaxing the metadata check alone would expose invalid scores. Audit routing masks, normalization, packing, schedules and MTP tensors, then validate against a pruned reference. Quant quality, fit and arithmetic accuracy for pruned models are unknown.

### 5.2 Test-Time Dynamic Top-K Expert Skipping
- **Concept:** Qwen4 activates Top-8 routed experts per token. Research shows many tokens have sharply skewed router probabilities where the 7th and 8th experts contribute < 2–3% of total weight.
- **Dynamic skipping (threshold-based or Top-6/Top-7):** Dropping experts whose normalized gate weight is below a small threshold (e.g., `p < 0.03` or capping `k=6` on easy tokens, re-normalizing the remaining weights) directly cuts routed-expert GDDR6 reads by **15–25%** with minimal quality loss on chat/prose. Very easy to prototype as an optional flag in `q36_qwen4_gpu.inc`.

### 5.3 TurboQuant / PolarQuant (2–3 Bit KV Cache Compression)
- **What it is:** Google Research's **TurboQuant** (randomized Hadamard/polar rotation + 2–3 bit quantization + 1-bit QJL residual correction) compresses KV caches **5×–6×** with near-zero accuracy loss and no calibration.
- **Note:** QuarkStar already applies a normalized Hadamard rotation before `q8_0`/`q4_0` KV packing (`docs/KV_CACHE.md`). Adding a 3-bit / 2-bit TurboQuant-style KV mode would cut 128K KV cache from ~1.35–1.67 GiB down to **~500–700 MiB**, easily fitting **128K–256K + MTP** even alongside a full desktop.

### 5.4 Custom BC-250 Native Formats (`OVERLKD` / `PreonStar` + `BCQ`)
- **What's happening in the community:** OVERLKD Studio's "HOT ROD" preview (`huggingface.co/spaces/overlkd/hot-rod-development-preview`) reports **100–163+ tok/s** and **128K context** on Qwen4-35B-A3B on a single BC-250 using a custom runtime (**PreonStar**) and GPU-native low-bit packing (**BCQ** — Binary-Coding / BC-250-native Quantization) + speculative decoding.
- **Status:** Not publicly released yet; worth monitoring.

---

## 6. Alternative Engines & Multi-Board Scaling

| Approach | Verified Community Result | Verdict for Your Board |
|---|---|---|
| **`Ninnix/q36` (QuarkStar Vulkan)** | 88–93 tok/s Qwen4, 176 tok/s Qwen3.6, 124K recall | **Best public single-board engine today.** Keep tracking upstream commits. |
| **`akandr/bc250-rocm` (ROCm + `llama.cpp`)** | ~60–78 tok/s on Qwen MoE | **Slower than your current QuarkStar Vulkan** and much higher kernel/driver maintenance. Skip unless you need ROCm for non-LLM compute. |
| **`TobiaszJ/qw6`** | High-speed custom BC-250 Vulkan C engine | Qwen3.6-only right now; good reference for `gfx1013` Vulkan shader tricks. |
| **2× BC-250 Distributed (`q36` pipeline)** | 32 GB pooled GDDR6 over Ethernet | **Best hardware upgrade path** if you ever want full **Qwen4 `UD-Q4_K_M`** or **`ISTA-DASLab` GSQ-RCO `IQ3_S`** quality (not needed just for speed). |

---

## 7. Board runs, 14 December

The [guarded runner](speedups/README.md) measured every candidate against control. Each passed CPU/GPU parity, byte-identical greedy text and logits, and seeded server replies. GPU top-k sampling and the 64 MB engram cache cleared the >1.5% repeatable gate, and run combined in the daily q36 branch `bc250/qwen4-daily`. PLE overlap, larger caches and the three flags did not. See [measurements](MEASUREMENTS.md) and [the ledger](LEDGER-speedups-20261214.md).
