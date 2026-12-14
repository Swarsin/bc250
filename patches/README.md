# Engine Patches for `Ninnix/q36` (`dc61b6e`)

All patches apply cleanly in order on top of [Ninnix/q36](https://github.com/Ninnix/q36) commit `dc61b6e2d637cf9d299949ece1254832a90d21c3`.

| # | Patch | Status | Summary |
|---|---|---|---|
| `01` | `01-qwen4-mtp-no-eos-draft.patch` | **Promoted** | Prevents Qwen4 MTP from drafting EOS, avoiding catastrophic recurrent-state re-prefill rewinds (`8.6 s → 0.25 s` at 3K context). |
| `02` | `02-qwen4-daily-topk-cache.patch` | **Promoted** | Adds Vulkan GPU top-k sampling shader (`+52%` at temp 0.7) and bounded 64 MiB striped engram LRU cache (`+2.9–3.5%` greedy, `+12%` sampled). |
| `03` | `03-qwen4-gsq-rco-support.patch` | **Verified** | Adds GLSL `IQ1_M` matvec kernel, mixed `IQ1_S`/`IQ3_S`/`IQ1_M` MoE dispatch, lazy `BF16` PLE conv dequant, and host-side `BF16` token embedding offload for `GSQ-RCO-IQ2_S`. |
| `04` | `04-qwen4-vulkan-checkpointing.patch` | **Verified** | Adds `Q36_PAYLOAD_VERSION_QWEN4_VULKAN` streaming GPU state save/load with `pread`/`FADV_RANDOM` whole-model fingerprinting (`120.2 s → 1.09 s` restore at 60K context, Stock/Huihui isolated). |
| `05` | `05-qwen4-nverify-suffix-draft.patch` | **Verified** | Generalizes Qwen4 batch verify to `N ≤ 8` with exact mid-block GDN/PLE/QSA rollback and wires `q36_mtp_lookup` suffix drafting (`+24.5%` CLI / `+18%` server on code edits). |
| `06` | `06-optional-tool-speculation.patch` | **Optional** | Enables `<`/`>` boundary-guarded MTP speculation on tool-calling requests (`70.1 → 87.3 tok/s` median, `+24%`). Kept opt-in because MTP batch verification resolves near-ties slightly differently from single-token decode. |
| `07` | `07-experimental-dflash2-drafter.patch` | **Experimental** | 5-layer Vulkan/GLSL DFlash2 block-diffusion drafter prototype (100% byte-identical parity, ~290–450 MiB VRAM saved, 4.07 tok/step on math; currently slower overall at `N=8` due to MoE unique-expert fan-out). |
