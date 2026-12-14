# AMD BC-250 — Qwen4-35B-A3B Local Inference Systems & Vulkan Optimization

A full-stack systems engineering project turning a repurposed **AMD BC-250** mining board (salvaged PlayStation 5 Oberon APU: `gfx1013`, 40 RDNA2 CUs, 14.84 GiB unified GDDR6) into a fast, thermally guarded, 24/7 local inference server for **Qwen4-35B-A3B** (35B-parameter, 3B-active hybrid Gated DeltaNet + Sparse Attention MoE model).

This repository contains the original C99/GLSL Vulkan engine patches (against [Ninnix/q36](https://github.com/Ninnix/q36) `dc61b6e`), Python service/telemetry watchdog and unit tests, reproducible guarded A/B benchmarking harnesses, remote SSH coding-agent launcher, and bare-metal CPU fault-isolation diagnostics.

---

## Hardware Setup

![AMD BC-250 open-air headless inference rig](docs/images/bc250-setup.jpeg)

Yes, it is a little jank — and it works remarkably well:
- **Board:** Salvaged AMD BC-250 (`gfx1013` PS5 Oberon APU, 40 RDNA2 CUs, 7/8 Zen 2 cores active, 14.84 GiB unified GDDR6, Kioxia PCIe 2.0 ×2 NVMe) mounted open-air on a cardboard test bench.
- **Cooling:** Stock passive server-blade shroud opened up and cooled by an **Arctic P14 Pro** 140 mm fan directly over the copper-heatpipe heatsink, a second 120 mm top fan over the rear heatsink/VRM zone, and a vertical side intake fan pushing air lengthwise through the fins. Keeps sustained 35B inference at **1,850 MHz (~150–165 W)** around **70–71 °C GPU** and **58 °C GPU VRM**.
- **Headless Operation:** Powered by an NZXT C650 PSU with a USB AX1800 Wi-Fi adapter (right) and no display attached (`multi-user.target`), freeing ~1.3 GiB of unified GDDR6 for 64K–128K context and serving a MacBook coding client over SSH.

---

## Key Verified Results

All measurements were taken on a single AMD BC-250 at **1,850 MHz** live GPU governor ceiling (no voltage, BIOS, or firmware mods) under hardware thermal/VRM/power telemetry (`bc250-vrm-dkms`), with strict GPU-vs-CPU parity and byte-identical output verification.

| Metric | Initial Baseline | Earlier Daily Build (`01`–`02`) | Promoted Production (`01`–`05`, `970daf4`) |
|---|---|---|---|
| **Greedy Decode (4K–8K)** | 8.6 tok/s (SSD) → 50.4 (resident plain) → 61.3 (MTP @ 1,175 MHz) | **89.0–91.9 tok/s** (MTP @ 1,850 MHz) | **89–92 tok/s** general / **119.9 tok/s** code edits (+18–25% via `N≤8` suffix drafting) |
| **Sampled Decode (Temp 0.7)** | 45.8 tok/s (full-vocab CPU logit readback) | **69.4 tok/s (+52%)** standard / **77.7 tok/s (+35%)** opportunistic | **70.8 tok/s** standard / **77.7 tok/s** opportunistic |
| **Prefill (2K)** | 378 tok/s (2 threads, 1,175 MHz) | **614–637 tok/s** (8 threads, 512 chunk, 1,850 MHz) | **614–637 tok/s** |
| **Session Restore (60K Context)** | **120.2 s** cold prefill (token-only replay) | 120.2 s | **1.09 s** load / **3.1 s** full turn (**~110× faster**, 100% text-identical) |
| **Session Restore (4K / 31K)** | 7.4 s / 57.1 s cold | 7.4 s / 57.1 s | **0.37 s** load (`3.3 s` / `3.7 s` turns), Stock/Huihui isolated |
| **Context & Long-Doc Recall** | 8K–32K (untested) | 64K MTP / 124K plain (56 tok/s) | **128K + MTP headless:** **6/6** recall at 124K tokens, **69–71 tok/s** (+25%), `1.79 GiB` min free |
| **Higher-Precision & Vision** | `UD-IQ2_XXS` text-only | Stock & Huihui `UD-IQ2_XXS` | + **`GSQ-RCO-IQ2_S`** (2.75 bpw mixed-quant, `82.5 tok/s`) + **Qwen4 Vision** (`mmproj-F16`) |
| **Tool-Calling Decode (Optional `06`)** | ~67–70 tok/s (MTP disabled on tools) | ~70.1 tok/s | **87.3 tok/s median (+24%)** on optional `bc250/qwen4-toolspec` branch |
| **Thermal / VRM Stability** | Unmonitored VRMs, Core 3 unstable | 25.7-min + 15-min soaks, 0 faults | **15-min Stock soak:** **474/475** identical, peak **71 °C GPU**, **58 °C GPU VRM**, **149.5 W**, 0 faults |

---

## Architecture & Engineering Highlights

### 1. Bare-Metal Hardware & OS Bring-Up ([core3-diagnostics/](core3-diagnostics/), [service/](service/))
- **Defective Silicon Isolation:** Diagnosed progressive cold-state faults on physical Core 3 (`cpu6`/`cpu7`) using custom RAM-only Linux diagnostic images (`diag.c`–`diag8.c`, `kernels.S`, rehearsed in QEMU) running 280+ SMT, P-state clock-ladder, op-cache, STIBP, and SMU +50 mV offset tests with 583-MSR diffs and MCA bank reads. Implemented deterministic Linux APIC fencing (`maxcpus=3`, keeping `0-5,8-15` online) to eliminate all machine checks.
- **Unified Memory Unlock:** Expanded the Vulkan GTT pool from **7.42 GiB → 14.40 GiB** via a dedicated Limine boot entry (`amdgpu.gttsize=14750 ttm.pages_limit=3959290 ttm.page_pool_size=3959290`) and headless `multi-user.target` boot, fitting full 35B MoE weights + 64K–128K context in unified GDDR6.
- **VRM Telemetry & Safety Watchdog:** Integrated [Hexxeh/bc250-vrm-dkms](https://github.com/Hexxeh/bc250-vrm-dkms) (`nct6687` SMBus → `bc250_vrm` hwmon) into a Python service supervisor (`serve.py`, `gpu-check.py`, `watch-cpu.py`, `25` unit tests) enforcing hard cutoffs (`80 °C` GPU/CPU, `68 °C` NVMe, `95 °C` CPU/GPU VRM with 3-miss SMBus fault tolerance, `200 W` PPT, `≥1.0 GiB` free RAM) and loopback-only (`127.0.0.1:8000`) API binding.

### 2. Custom C / Vulkan Engine Engineering ([patches/](patches/))
- **MTP EOS Rewind Fix (`01`):** Root-caused an 8.4 s stall at 3K context where accepting a drafted EOS triggered `q36_session_rewind` and rebuilt Qwen4's recurrent Gated DeltaNet state from scratch. Deferring EOS to plain decode dropped follow-ups from `8.6 s → 0.25 s`.
- **Vulkan GPU Top-K Sampling & 64 MiB Striped Engram LRU (`02`):** Replaced 1 MB/token full-vocab GPU→CPU logit transfers with an on-GPU top-k (`k ≤ 64`) reduction shader (**+52%** at temp 0.7), and cached hot NVMe Q8_0 engram rows (474K rows, 58–99.6% hit rate) for **+2.9–3.5%** greedy decode and **+12%** standalone sampled gain.
- **Mixed-Quant `IQ1_M`/`IQ1_S`/`IQ3_S` Shaders (`03`):** Added a GLSL `IQ1_M` matvec path (`vulkan/quant_matvec.comp`), mixed-quant MoE expert dispatch, lazy `BF16` PLE conv dequantization, and host-side `BF16` token embedding offload (saving 970 MiB VRAM) to run `ISTA-DASLab/Qwen4-35B-A3B-GSQ-RCO-IQ2_S` (2.75 bpw) with GPU-vs-CPU parity.
- **True Vulkan GPU State Checkpointing (`04`):** Implemented `Q36_PAYLOAD_VERSION_QWEN4_VULKAN` streaming all 30 GDN recurrent states/conv histories, PLE history, 10 full-attention quantized KV + QSA sparse-index caches, MTP state, and GPU logits to disk (`64 KiB` streaming buffer), keyed by a `pread`/`FADV_RANDOM` whole-model fingerprint (guaranteeing Stock vs Huihui isolation) — restoring a 60K-token session in **1.09 s** vs **120.2 s** cold.
- **Generalized N-Token Batch Verification (`N ≤ 8`) + Suffix Drafting (`05`):** Extended `qwen4_delta_verify`, tiled Q6_K LM-head projection, and exact mid-block partial-acceptance rollback (`1 < keep < N`) across GDN states (GPU replay), conv histories, and 4-token pooled QSA indices, then wired `q36_mtp_lookup` suffix drafting (**+24.5%** CLI / **+18%** server on code edits, 0% regression on prose).
- **Optional Tool Speculation (`06`) & Experimental DFlash2 Drafter (`07`):** Boundary-guarded (`<`/`>`) tool-call MTP (`+24%` tools-offered greedy speed) and a working 5-layer Vulkan/GLSL **DFlash2** block-diffusion drafter prototype (100% byte-identical parity, ~290–450 MiB VRAM saved, 4.07 tok/step on math; kept experimental while investigating MoE expert fan-out bandwidth at `N=8`).

### 3. Reproducible A/B Benchmarking & Rejected Ideas ([benchmarks/](benchmarks/), [docs/MEASUREMENTS.md](docs/MEASUREMENTS.md))
Every promoted change passed alternating control-vs-candidate benchmarks (`benchmarks/board.py`, `benchmarks/features.py`), GPU-vs-CPU parity, byte-identical greedy/logit checks, and multi-minute VRM-monitored soaks. Candidates that failed ROI or thermal gates were empirically rejected and documented:
- **2,000 MHz daily ceiling:** Reached 79 °C GPU / 78.6 °C CPU (1 °C below stop) for only +4.5% decode → kept daily ceiling at **1,850 MHz**.
- **Async PLE overlap (+1%), 128/256 MiB engram caches (no hit-rate gain over 64 MiB), and 3 generic Vulkan flags (±0.5%):** Dropped.

---

## Repository Layout

```text
├── patches/              # Clean, ordered C/GLSL patches on Ninnix/q36 @ dc61b6e
├── service/              # Systemd user service, CLI (`qwen`), safety watchdog, configs & unit tests
├── benchmarks/           # Guarded A/B benchmark harness, feature/checkpoint gates, soak & needle scripts
├── client/               # Sanitized Apple Silicon SSH tunnel + coding-agent launcher template
├── core3-diagnostics/    # Bare-metal Zen 2 core-3 silicon fault-isolation notes & C/asm sources
└── docs/                 # Full measurements, optimization research, and daily runbook
```

---

## Applying the Engine Patches

Model weights and upstream repositories are intentionally not vendored here. To rebuild the patched engine on an AMD BC-250:

```bash
git clone https://github.com/Ninnix/q36.git
cd q36
git checkout dc61b6e

# Apply promoted + verified patches in order (see patches/README.md for optional/experimental patches)
for p in 01-qwen4-mtp-no-eos-draft.patch \
         02-qwen4-daily-topk-cache.patch \
         03-qwen4-gsq-rco-support.patch \
         04-qwen4-vulkan-checkpointing.patch \
         05-qwen4-nverify-suffix-draft.patch; do
  git apply "../patches/$p"
done

nice -n 15 make -j2 vulkan-bc250
```

> **Note:** On a 14.8 GiB BC-250, close desktop apps or build headless (`multi-user.target`) when compiling all Vulkan shaders to maintain RAM headroom.

---

## Upstream Credits & License

- **Inference engine base:** [Ninnix/q36 (QuarkStar)](https://github.com/Ninnix/q36) — MIT License.
- **VRM SMBus kernel driver:** [Hexxeh/bc250-vrm-dkms](https://github.com/Hexxeh/bc250-vrm-dkms).
- **Models tested:** Unsloth `Qwen4-35B-A3B-UD-IQ2_XXS`, `huihui-ai/Huihui-Qwen4-35B-A3B-abliterated-GGUF`, `ISTA-DASLab/Qwen4-35B-A3B-GSQ-RCO-GGUF`, and `RadixArk/Qwen4-35B-A3B-Dflash2`.
- Original scripts, harnesses, documentation, and patches in this repository are released under the [MIT License](LICENSE).
