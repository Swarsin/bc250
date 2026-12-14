# Qwen4 on the BC-250

The daily profile is stock (unsloth) Qwen4-35B-A3B UD-IQ2_XXS with MTP depth two, 65,536 context, q8_0 keys and q4_0 values, 512-token prompt chunks, eight helper threads, a 64 MB engram row cache, GPU top-k sampling, and a 1,850 MHz live GPU ceiling. Huihui (abliterated) runs the same profile at the same speed. Switching between them takes one command. See [measurements](MEASUREMENTS.md) and [progress](PROGRESS.md).

The engine is the local q36 branch `bc250/qwen4-daily` (617d0b5). It carries three changes on upstream dc61b6e:
- the MTP end-of-sequence fix ([patch](patches/qwen4-mtp-no-eos-draft.patch), also on branch `bc250/qwen4-mtp-no-eos-draft`);
- GPU top-k sampling and the bounded engram cache ([patch](patches/qwen4-daily-topk-cache.patch), applied on top of the fix).

The launcher refuses MTP if the fix is missing, and refuses the engram cache if q36 lacks it. Both new features produce the same tokens as before. Top-k sampling only applies when a request sets top_k between 1 and 64 at a temperature above 0.

## Daily commands on the board

```bash
~/board_work/llm/qwen status                 # models, memory, temps, governor, profile, API
~/board_work/llm/qwen start                  # profile.json defaults: stock, MTP, 64K
~/board_work/llm/qwen switch huihui          # stop, then start Huihui with the same profile
~/board_work/llm/qwen switch stock           # back to stock
~/board_work/llm/qwen chat
~/board_work/llm/qwen chat "Explain this Git error in two sentences."
~/board_work/llm/qwen stop
```

`start` and `switch` take `[stock|huihui] [mtp|plain]` and these flags:

| Flag | Values | Notes |
|---|---|---|
| `--ctx` | 4096 … 131072 | 65,536 is the daily setting. 131,072 is plain-only (see below). |
| `--ctk`, `--ctv` | f16, q8_0, q4_0 | KV cache types. The daily setting is q8_0/q4_0. |
| `--kv-disk-mb` | 0 or 1024–16384 | Per-variant disk cache under `kv-cache/<variant>/`, mode 0700. Qwen4 replays it, so it does not speed up a restart. Off by default. |
| `--mtp-opportunistic` | | MTP at temperature > 0 (78 vs 69 tok/s at 0.7, top_k 20). Draft tails are taken greedily, which changes sampling. |
| `--engram-cache-mb` | 0, 64, 128, 256 | RAM cache for engram rows; 64 is the daily setting. It counts toward the memory check. 128 gave no more hits than 64, and 256 does not fit beside the desktop. |
| `--chunk`, `--threads` | 128/256/512, 2/4/8 | Keep 512 and 8. |

To change the defaults, edit `profile.json`. The launcher checks free memory against the chosen context before loading. A profile that would cross the 1 GiB stop line is refused.

Chat streams answers in the terminal. In interactive mode use `/new`, `/think` or `/quit`. The server keeps running when you exit the chat.

## Long documents

The 64K daily profile retrieved planted facts correctly at 31K and 63K tokens. A 63K-token prompt takes about 2 minutes before the first word. For up to about 125K tokens, use plain decoding with 4-bit keys:

```bash
~/board_work/llm/qwen switch stock plain --ctx 131072 --ctk q4_0 --ctv q4_0
```

A 124K-token document takes about 4 minutes 45 seconds before the first word, then decodes at 56 tok/s. Retrieval was correct. MTP at 128K does not fit beside the desktop. A text-console (headless) session frees about 0.5 GiB, but it is untested.

Each new question about the same document is reprocessed from the start. Qwen4's recurrent state cannot be rewound to the end of the document, so reuse only works when a conversation continues exactly from the previous reply.

## Huihui and tools

Huihui needs the instruction that the [Mac launcher](orca-mac/launch) appends: "Use the provided tools for repository questions. Call read with the requested path, then wait for a real tool response. Never invent file contents, tool output, or placeholders." With that instruction it matched stock on every tool test. Without it, it wrote placeholder tool results and invented a version number. Stock was correct without the instruction. In either case, check that Pi actually reads the files and review its diffs.

## Coding from the Mac

Use [Orca setup](orca-mac/README.md). The Mac runs the agent in the project directory. Qwen4 runs on the BC-250. Requests go to the board over SSH. No paid API key is needed. The context setting there can now be 65536.

## Local API

The server listens on `http://127.0.0.1:8000/v1` on the board. Both variants use model ID `qwen4-35b-a3b`. Only local clients or a forwarded SSH connection should reach this unauthenticated port. Never expose it directly.

- **Temperature.** Use temperature 0 where you can. Any temperature above zero copies the whole vocabulary to the CPU for every token: 45 tok/s instead of 81.
- **Tools.** Requests with tools decode without MTP.
- **Prefix cache.** Keep the system prompt, tool schemas and message history stable between turns. The server caches one active prefix, so interleaving unrelated conversations causes long reprocessing.

```bash
curl -fsS http://127.0.0.1:8000/v1/models
```

## After a restart

1. Select **BC250 LLM test** in Limine; the normal CachyOS entry stays as the fallback. Keep maxcpus=3 and the core fence; never online CPUs 6 and 7.
2. Run `~/board_work/llm/qwen status`. Check these values:
   - CPUs online should be `0-5,8-15`.
   - GTT should be about 14.40 GiB.
   - The governor ceiling should read `1850 MHz (ok)`. After a boot the governor starts at 1,000–1,850 MHz, which is already the daily ceiling, so nothing needs reapplying.
3. Close memory-heavy desktop apps, then `~/board_work/llm/qwen start`. Loading takes about 25 seconds.

The live ceiling is not a boot setting. To run cooler, lower it in two places. Set `gpu_ceiling_mhz` in `limits.json` to 1500 or 1700. Then run `cyan-skillfish-performance-mode --range 1000 <MHz>`. 1,500 MHz is the efficiency knee: 74 tok/s MTP decode at about 120 W peak, against 86 tok/s at about 153 W for 1,850.

## After a kernel, Mesa or q36 update

- **Kernel.** Make sure the trial Limine entry still boots the new kernel. Run `journalctl -k -b | grep active_cu_number`; it should report 40 (the patched amdgpu). Then run `qwen status`.
- **Mesa.** Run one short check before daily use: `python3 -B tune-bench.py check stock -- -t 8 --prefill-chunk 512 --prompt-file tests/long_context_story_prompt.txt --ctx-start 2048 --ctx-max 2048 --gen-tokens 128 --warmup`. Expect about 600 prefill and 69 decode at 1,850 MHz.
- **q36.** In `q36`, run `git fetch`, then `git rebase origin/main` on branch `bc250/qwen4-daily` (or apply `../patches/qwen4-mtp-no-eos-draft.patch` and then `../patches/qwen4-daily-topk-cache.patch` on a fresh tree). Stop the service, then rebuild with `nice -n 15 make -j2 vulkan-bc250`. The shader build is the step that ran short of RAM before, so close desktop apps first. Then run `python3 -B speedups/board.py long control` and compare it with `long daily` before daily use.
- **Rolling back the engine.** Stop the service and run `git switch bc250/qwen4-mtp-no-eos-draft` in `q36`. Copy the six binaries from `rollback/6c9ff78/` back into `q36/` (check them against `SHA256SUMS`), and set `engram_cache_mb` to 0 in `profile.json`. The previous `serve.py`, `profile.json` and DAILY.md are kept there too.

## Monitoring and recovery

While the service runs, `serve.py` samples the sensors every 0.25 s under load and every 0.75 s otherwise. It stops the service if any of these happens:
- GPU edge or CPU temperature reaches 80 °C.
- NVMe reaches 68 °C.
- CPU or GPU VRM reaches 95 °C (when `bc250_vrm` is loaded; sampled every 2 s).
- Sampled PPT exceeds 200 W, or reads 0 W three times in a row.
- Available memory falls below 1 GiB.
- The governor ceiling differs from `limits.json`.

The limits live in `limits.json`. The code refuses values above 82/82/70/105 °C and 220 W.

These are conservative stop conditions, not hardware ratings. VRM temperatures, rail voltage and current come from `bc250-vrm-dkms` (`bc250_vrm`). Samples go to `runs/*.csv` and contain no prompt text. Review logs with `journalctl --user -u bc250-qwen4 -n 20 --no-pager`. If the monitor stops the service, investigate before restarting; it does not restart itself.

Never run a second model process at the same time on this shared memory pool. That includes benchmarks: stop the service first. The old setup.sh, start.sh, llm.sh and qwen4.sh scripts are archived in `legacy/` and must not be run.

## Clock experiments

`clock-rung.sh <MHz>` runs the four-benchmark ladder rung. `at-ceiling.sh <MHz> -- <command>` runs one command under a temporary ceiling. Both need the service stopped, and both restore the `limits.json` ceiling on exit. At 2,000 MHz, VRMs are not the limit: GPU VRM peaked at 66 °C. The GPU edge and CPU are the limit. Two minutes of sustained decode reached 79 °C GPU and 78.6 °C CPU, 1–2 °C under the 80 °C stop, at 169 W. That bought about 4.5% decode over 1,850 MHz. It is not the daily setting.

## Engine builds and speed-up trials, 14 December

The runner [speedups/board.py](speedups/README.md) tested each candidate under the guard against control. Results are in [measurements](MEASUREMENTS.md), and every decision is in [the ledger](LEDGER-speedups-20261214.md). Promoted:
- **GPU top-k sampling:** +51% at temperature 0.7, or +35% with opportunistic MTP.
- **64 MB engram cache:** +2–4% prefill and greedy decode, and +12% at temperature 0.7 on its own.

Not adopted:
- PLE overlap during MTP (+1%);
- 128 MB and 256 MB caches;
- the router, MoE GEMM and delta-column flags (all within ±0.5%).

The runner's `control` choice runs the current binary without the two settings, so it still measures the old behaviour. Never put other experimental `Q36_` variables in the service. Leave the daily ceiling at 1,850 MHz.
