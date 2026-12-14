# Core 3 investigation notes (started 2026-12-13)

Goal: get physical core 3 (cpu6/cpu7) working, or know exactly why it can't.
Board: BC-250, BIOS P3.00, microcode 0x8407007, 7 good cores, 40 CUs. `maxcpus=3` + bc250-online-cpus fence core 3.

## Established before run 1
- First conversation's evidence was two stress-ng runs of <1 s at 3.5 GHz boost. Never tried: lower clocks, voltage, MSR compare, MCA banks.
- Journal 00:28:19: cpu6 took #SS(0) at stress-ng+0xf1782f = `push [rbp+0x10]`, right after `push [rbp+0x18]` with the same rbp worked.
  A 32-bit displacement can't make that address non-canonical, so rbp or the address was bad at that instant. CORRECTION after run 1: this does not prove an ALU/AGU fault; a register restored wrongly after an interrupt/page fault between the two pushes looks identical.
- cpu6/cpu7 each stayed online >1 s running kernel code before failing, so the core is not dead.
- "parity error" reset flag (bit 30) is present on every boot including stock: not evidence.
- SMU msg 0x98 can only write 0xFF: no firmware-level 7-core mask through it.
- SMU levers: q0 0x36 per-core soft max clock, q3 0x25 per-core OC clock, q3 0x0F force CPU VID (shared rail), q3 0x4D VID offset +-0.2 V.
  Stock ~1180 mV @3.5 GHz. Tool authors' hard limit 1325 mV (one of them killed a board with uncapped VID).

## Run 1 (RAM-only boot, core3.sh install / collect / remove)
28 unit tests x 12 configs + MSR compare (core 1 / 7 / 3) + MCA banks. No voltage changes. No disk mounted.
How to read it: fails at 800 MHz too -> not timing/voltage, hard defect. Passes when slow -> find Fmax, then voltage.
Fails only with/without op cache -> maskable with IC_CFG bit 5. MSR differs from core 7 -> missing firmware init.

## Run 1 result (01:27-01:36): core 3 passed EVERYTHING
- 280 core 3 test runs (cpu6 + cpu7, 899-3491 MHz, op cache on/off, SSBD), 0 errors, 0 exceptions, no MCA records. Speeds within 1% of core 7, so it really ran.
- 583 MSRs compared: only per-CPU addresses/counters differ -> "missing firmware init" ruled out for this boot.
- So the failure was not reproduced. Open explanations:
  A. First-reboot effect: both failing boots (00:03, 00:18) were the FIRST warm reboot after 0x77->0xFF. Run 1 was the 4th.
  B. Run 1 avoided the trigger: nohz_full kept ticks/kernel entries off core 3, sibling offline, other cores idle.
  C. stress-ng does something the unit tests don't.

## Run 2 (same image twice)
Exact failing program + exact failing boot options (maxcpus=3 isolcpus=3-15 irqaffinity=0-2), then kernel-entry tests, zstd, 22 stressors, 81 cpu methods, SMT pair, all 16 threads.
- 2a warm: several reboots after the mask was set.  - 2b cold: power off, boot CachyOS (service sets mask), first reboot -> diag.
- 2a pass + 2b fail => A (fix = a second warm reboot). Both fail => B/C, the failing step says which. Both pass => look at GPU/governor/disk, then soak.
QEMU for rehearsals lives in ~/.cache/bc250-qemu (run.sh / newlog.sh / getlog.sh).

## Run 2a result (warm, 6th boot after the mask was set, 01:54-02:07): 0 failures in 158 tests
- Exact failing program + exact failing boot options: cpu6 60 s ok, cpu7 60 s ok, same speed as core 7 (1444-1446 ops/s). Last night it died in 0.3 s.
- 36 unit tests, 22 stressors, 81 cpu methods, zstd, SMT pair, and all 16 threads (cpu 120 s, zstd, cpu+matrix+vm 120 s, 80 C) all ok. No MCA records.
- So explanations B (test avoided the trigger) and C (stress-ng special) are out for this boot state.
- Left: A (first-reboot effect) or the full system (amdgpu/governor/disk). The first conversation says the 00:03 crash was logged before amdgpu loaded (from a photo, not re-checked), which favours A.
- Odd: undocumented MSR c0011083 on core 3 only = 1bc6b5ad1ad6b5ad (one 5-bit field 28 instead of 13). In run 1 it was normal. Varies by boot, core 3 passed with both. Compare in run 2b.
- The OOM kill during "--malloc 1 --malloc-bytes 64m" is benign: on cpu8 with a 1500 MiB cap the same command also fills memory to the cap, gets OOM-killed 19 times and still exits 0.

## Run 2b result (COLD: PSU off -> CachyOS applied mask 02:15 -> first reboot -> diag 02:17): core 3 FAILS, but only with BOTH threads busy
- Single thread (sibling offline) is clean again: exact program 60 s on cpu6 and on cpu7, 36 units, 22 stressors, 81 methods, zstd x5.
- Both threads busy: "core 3 both threads" cpu7 SIGSEGV at 40.75 s; "ALL 16" cpu7 SIGSEGV at 7.6 s; "ALL 16 oversubscribed" cpu6 SIGSEGV at 41.45 s. ALL-16 zstd (12.5 s) ok. Core 7 pair and all other cores clean. No MCA records.
- ~3 failures per ~90 s of SMT load. Run 2a (6th boot) ran the SAME steps for 300 s with 0 failures -> P(0 | same rate) ~ e^-10. So the boot state matters.
- Run 1 never co-loaded the siblings (every config had sib=0, sibling offline), so it could not have seen this.
- No kernel register dump: stress-ng's stressor has its own SIGSEGV handler ("[child pid] stressor terminated with unexpected signal 11" is printed by the child), so the kernel stays quiet. Run 3 traces stress-ng with ptrace to get the faulting instruction + registers.
- c0011083 on core 3: normal in run 1 (pass), 28-field in 2a (pass), normal in 2b (fail) -> not the switch.
- Failing boots so far: 00:03, 00:18, 02:17 = all FIRST reboot after a cold mask apply, all 12-35 min after power-on. Passing SMT boot: 01:54 = 6th boot, ~1h48 after power-on. A (first reboot) and T (time since power-on) are still confounded.

## Run 3 (diag3.c): rate, fault capture, fixes, all in one boot
Steps: core 7 pair control; core 3 pair stock 120 s traced + 60 s untraced; one thread busy + sibling ONLINE idle (each way);
fixes on the pair: boost off 3200, P1 2550, P5 1600, op cache off, STIBP (MSR 0x48 bit 1, read back after); my unit tests on one thread with stress-ng on the other (both ways);
stock pair mid check and end check (drift), all 16. Supervisor restarts stress-ng after each failure and counts them, APERF/MPERF per step, c0011083 watched.
Sequence: install -> poweroff + PSU off -> CachyOS (mask) -> reboot -> diag (3a = first reboot) -> diag again (3b = second reboot) -> CachyOS -> collect.
3a fails + 3b clean => A (first reboot after unlock). 3a end check still failing ~40 min after power-on and 3b clean => not T.

## Run 3 result (cold 02:48:58, mask applied; diag boot 1 02:51 = 1st reboot, boot 2 02:54 = 2nd reboot)
- Boot 1: core 7 pair control ok, then KERNEL PANIC during "CORE 3 both threads, stock" (~70 s in). Blue drm_panic screen; panic=15 rebooted.
- Boot 2 (resumed at the next step, core 3 pair untraced): died within seconds.
- => Hypothesis A (only the FIRST reboot after unlock is bad) is FALSE: the 2nd reboot was bad too.
- All bad SMT boots so far are 2-35 min after a cold power-on; the one clean SMT boot (2a) was 1h48 after. T (warm-up/time) or R (random per boot) remain.
- Kernel-mode faults now (panic via oops=panic), not just user SIGSEGV. No MCE reported at the next boot.

## Run 4 (diag4.c): fixes first, crash capture
- kexec_file_load(KEXEC_FILE_ON_CRASH) at start (crashkernel=256M added to cmdline); capture kernel = same vmlinuz + crash.img (same /init),
  parses /proc/vmcore (VMCOREINFO + printk ringbuffer), writes the last 260 kernel messages + MCA banks of the crashed CPU to the log, reboots.
- Fault records are copied to the log every 3 s, so a panic loses nothing.
- Order: core 7 control, core 3 pair stock 60 s (start check: proves bad state), cpu6-only 240 s + cpu7-only 60 s (fallback = SMT off on core 3),
  pair at P5 1600, P1 2550, 3200 no boost, op cache off, STIBP, cpu6 busy + cpu7 online idle, pair stock (end check), units under noise, all 16.
- After each crash: board reboots to the menu, pick the diagnostic again, it resumes at the next step.

## Run 4 result (cold 03:18, diag 03:20): kexec capture kernel HUNG
- Log: crash capture armed, core 7 pair control ok (3492 MHz), then died in "CORE 3 both threads, stock (start check)" with nothing written.
- User saw a kernel booting and stuck "at some input devices stage" = the capture kernel (USB/XHCI/HID are built in; reset_devices/irqpoll; it may also have booted on core 3, the panicking CPU). Power-cycled at 03:44.
- msr c0011083 is DYNAMIC: changed on cpu0 and cpu14 during the core 7 step (39ce739c39ce739c -> 38e739dc.../1ce73b9c...). Not a per-boot constant.

## Run 5 (diag5.c): ramoops instead of kdump
- cmdline: reserve_mem=2M:4096:bc250oops (named region, same address every boot), panic=20, softlockup_panic=1 hardlockup_panic=1 (nosoftlockup removed), drm.panic_screen=kmsg.
- ramoops (mem_name=bc250oops, record 512K, console 256K, ecc, unbuffered) loaded at start; next diag boot mounts pstore, logs the report, deletes it.
- Step 2 = deliberate sysrq crash on cpu0 to prove reports survive the warm reboot on this board. QEMU: address 0xb7400000 both boots, full panic text recovered.
- Needs the user to pick the diagnostic right after each crash (a CachyOS boot in between reuses that RAM).

## Run 5 result (cold 13:01 after the board was OFF ALL NIGHT; diag 13:05-13:13, 9 boots): ramoops capture WORKS
- Test crash on cpu0 recovered in full (ramoops @0x440400000 every boot). Every later crash report recovered too.
- Core 7 pair control ok (3492 MHz). Core 3 start check (pair, stock) -> kernel oops on cpu7 in kmem_cache_alloc (bad address 0x1b0030) -> panic.
- Core 3 ONE THREAD (cpu6, cpu7 offline) at stock 3350 MHz: 40 crashes in 14.7 s (it was clean single-threaded last night!).
- cpu7 alone: kernel oops (NULL deref in step_into_slowpath) -> panic.
- Core 3 pair at P5 1600 MHz (measured 1597): 120 s, 0 failures, at 1181 mV.
- Pair at 2550, at 3200 no boost, op cache off, STIBP, cpu6 busy + cpu7 idle: each crashed within seconds.
- FAULT SIGNATURE (ptrace, 6 detailed): wrong ADDRESSES for rsp/rbp-relative accesses while the architectural registers are right:
  push [rbp+0x10] right after push [rbp+0x18] -> #SS (same stress-ng offset 0xf1782f as the very first crash last night),
  movaps [rbp-0x10] right after push rbp/mov rbp,rsp/sub rsp,16 -> #GP, mov rax,[rsp+0x58] -> fault at 0xffff3c78.
  => stack-pointer tracking / stack-relative address generation (stack engine / memfile) fails at speed.
- Same voltage, only frequency differs => a SPEED (timing) fault on core 3. Fmax of core 3 varies with state:
  >=3.5 GHz (01:27-01:54, board on >1 h), SMT-only failures (cold starts after a warm evening), <2.55 GHz even single-threaded (after a night off).
  Most likely why AMD fused this core off.

## Run 6 (diag6.c): find core 3's ceiling in the coldest state, test the SMU per-core cap
- Ladder on core 3 pair (P-state MSR caps, verified by APERF): 1600 (300 s, cpu+matrix+vecmath), 1820, 1960, 2325, 2550; stops at first failure (st.cfg_id), crash counts as failure.
- SMU q3 0x25 per-core target clock (core<<16|MHz), q3 0x26 release: tried on core 7 first (APERF must show ~1600, then back to ~3490), then core 3 at 1600 stock requests.
  Why: a cap for daily use must hold BEFORE cpu6/7 come online; cpufreq scaling_max_freq only exists once the CPU is online. q0 0x36 soft max is on the amdgpu queue -> unsafe in the normal OS.
- Final: all 16 threads loaded with core 3 held at 1600 (realistic rail/thermal conditions).
- Voltage not used: core 3 fails at 2550 at the voltage where other cores do 3500; the safe +V range would buy far less than that.

## Run 6 result (cold: PSU off >30 min; diag 14:33-14:48, 2 boots)
- SMU q3 0x25 per-core target clock WORKS as a hard per-core clock override: core 7 1600 -> APERF 1597 under load; 0x26 -> back to 3492. Reply = echoed argument.
- Core 3 pair ladder (P-state MSR caps): 1600 mixed load 300 s clean; 1820: 1 fault per thread in 180 s -> ladder stopped.
  1820 fault: movaps [rbp-0x10] right after push rbp/mov rbp,rsp/sub rsp,16 -> si_addr 0xfffffffffffffff0 = address computed with rbp = 0
  (the value just copied from rsp was not seen by the address generator). Other: push [rbp+0x10] after push [rbp+0x18] (again offset 0xf1782f).
- Core 3 pair at 1600 via SMU 0x25 (cap applied ~0.2 s after onlining): 120 s clean, 1181 mV, 46 C.
- ALL 16 threads (mixed load), core 3 at P5 1600 via MSR: kernel crash 70 s in. All faults on cpu6/cpu7 only:
  user SIGBUS/SIGSEGV x4, then kernel oops on cpu7 in mntget: percpu pointer loaded as 0x100040000 (bit 32 set, wrong value) -> panic.
  => 1600 is NOT safe once the rest of the chip is loaded (rail droop/heat/noise). No telemetry from that step (fixed in run 7).

## Run 7 (diag7.c)
- Cap (q3 0x25) applied while cpu6/7 are OFFLINE, then online, then APERF in 6 windows over 0.3 s on a spin load -> "cap held"/"CAP NOT HELD".
  This is the mechanism a daily-use service would need. At step end: MCA scan, offline cpu6/7, then release (0x26), so core 3 is never online uncapped.
- Control: 14 threads (all but core 3) mixed load 120 s.
- Ladder with ALL 16 threads loaded, core 3 capped 800/1200/1400/1600 (180 s each, 1600 120 s), stop at first failure.
- Soak 600 s, all 16 threads, core 3 at the best passing cap.
- Telemetry every 3 s (Q + flushlog): APERF MHz of cpu6/7/0/14, SMU rail mV, Tctl.

## Run 8 (diag8.c, staged at staging/run8.img; NOT installed yet; run 7 first)
- User approved (2026-12-13, "ok") a one-time +50 mV CPU voltage test for core 3.
- SMU q3 0x4D takes float volts (bc250_smu codec pack_f32); hardware is never sent more than +50 mV (clamped in code).
- Independent check: SMN 0x5A010 = SVI2 CPU plane telemetry, VID in bits 23:16 (1188 mV vs SMU 0x36 1181 mV in run 6). 0x5A00C = SoC plane (912 mV).
- Guard: SMU or SVI2 reading > 1300 mV -> offset 0 at once, step aborted, all later voltage steps skipped. Offset reset to 0 at every boot and every step end.
- Plan: core 7 +50 mV (does the offset reach the regulator), then interleaved ladders on the core 3 pair (P-state MSR, boost off, like run 6):
  1820/1960/2325/2550, stock vs +50 mV, each ladder stops at its own first failure; then ALL 16 threads, core 3 capped FULLCAP, +50 mV.
- TODO before install: set FULLCAP to the lowest cap that failed under full load in run 7.
- QEMU: run-r.sh now takes IMG=path, so a staged image can be rehearsed without touching core3-diag.img.

## Run 7 result (cold: PSU off; diag 19:47-19:54, 2 boots)
- Control: 14 threads (core 3 off) mixed load 120 s: ok, 3492 MHz, 75 C, 1193 mV. The rest of the board is stable.
- Cap applied while cpu6/7 offline HOLDS from the first moment: cap check 903/898 MHz on both threads (SMU floor ~898 for "800").
- Core 3 alone capped 800: 30 s clean at 899 MHz and only 824 mV (the SMU drops the rail to fit 900 MHz when nothing else runs).
- ALL 16 threads, core 3 "capped 800": core 3 actually ran 1552 MHz = 3492/2.25 the whole time (38 samples), 1218-1224 mV, 76 C.
  => with its CCX neighbours at 3492, core 3 cannot be clocked below ~1552 (most likely shared CCX clock source, max divider 2.25).
  Crashed ~120 s in: faults on cpu6/cpu7 only, kernel NULL deref in path_openat on cpu6 -> panic.
- PRACTICAL VERDICT: no safe cap exists for daily use. Under any real all-core load core 3 runs >= ~1.55 GHz and fails within 1-2 min
  in the cold state, with wrong values reaching the kernel. Keep core 3 fenced.

## Run 8 final plan (installed as core3-diag.img; run 7 image archived as archive/run7.img)
- core 7 +50 mV offset check; core 3 capped 1600 + other CCX (cores 4-7) busy; core 3 capped 1600 + own CCX (cores 0-2) busy;
  interleaved stock/+50 mV ladders 1820-2550 on the core 3 pair; ALL 16 threads core 3 "capped 800" (runs ~1552) at +50 mV.
- Telemetry now also cpu2 (CCX0) and cpu8 (CCX1) clocks, plus SVI2 mV.

## Run 8 result (cold: off 20:03-20:46; diag 20:50-~20:53, 4 boots, then a HARD FREEZE; user powered off, back 21:26)
- +50 mV offset WORKS: core 7 under load SMU 1243 / SVI2 1244 mV (normal ~1190); 0x4D reply = 0x3D4CCCCD (0.05f). Reset to 0 verified (824 idle).
- core 3 capped 1600 (cap set while offline) + other CCX (cores 4-7) busy: crash 0.5 s after start (cpu6/7 faults, kernel NULL deref step_into_slowpath).
- core 3 capped 1600 + own CCX (cores 0-2) busy: crash 0.5 s after start (kernel NULL deref map_id_down on cpu7).
- core 3 pair 1820 stock voltage (P-state MSR): crash 0.13 s after cpu7 online (bad address 0x5fffd5209 in cmp_map_id).
  Run 6 (14:40, same test, same cold state): first fault after 84 s.
- core 3 pair 1820 +50 mV: board FROZE within 3 s of step start (no panic, no reboot; no log lines flushed). Whether the offset was already on is unknown.
- CCX question unanswerable: both loads crash instantly now.
## CONCLUSION: core 3 is DEGRADING. Cold-state results, same time after power-on:
  02:17 stock single thread ok, pair fails 8-40 s | 13:05 stock single thread fails every 0.25 s, 1600 pair ok |
  14:40 1600 ok 300 s, 1820 first fault 84 s | 20:52 1820 fails 0.13 s, 1600 with load 0.5 s, then whole-board freeze.
  Plus: under all-core load core 3 can't be clocked below ~1552 (run 7). => no usable configuration. Stop running core 3.
  Run 9 (warm test) cancelled: would only wear core 3 further and can't change the outcome.
- Possible cleanup: mask core 3 off in hardware (SMN 0x0115A870 = 0xF7) so BIOS never starts it. 0x98 takes no mask value (SMU sets 0xFF);
  a direct SMN write after 0x98 is untested. Needs user approval.

## Core 3 off in hardware (user approved 2026-12-13): core3-off/
- 0x98 takes no mask value (arg0 = register 0x0115A870; the SMU writes 0xFF). Plan: direct SMN read-modify-write of the low byte to 0xF7.
- bc250-online-cpus (new): 16 CPUs -> skip cpu6/7 (as before); 14 CPUs -> bring all up ONLY if the mask reads f7 (two equal reads),
  else bring up nothing more; 12 -> all. Afterwards any online CPU with APIC 6/7 is offlined at once. Sandbox-tested.
- bc250-core3-off: writes low byte f7 only when it reads ff; keeps upper bits; restores the SMN index. Sandbox-tested.
- core3-off.sh try|check|install|undo. install = drop-in ExecStartPost on bc250-8core-unlock (core3-off.conf sorts before governor.conf,
  so the governor is still stopped). Unlock script's cmd_boot leaves a non-0x77/0xFF mask alone, so 0xF7 survives warm reboots.
- Fallback if 0xF7 hangs POST: power off -> stock 0x77 -> unlock -> 0xFF -> old fenced 8-core setup (no drop-in until 'install').
- RESULT (21:50): direct SMN write ignored (0xFF read back). The mask is only writable by the SMU. 0x98's "arg1" (0x3B10A8C) is
  arg_high of a 64-bit argument (bc250_smu mailbox: arg_addr+4), so it is an address half, not a mask value -> no known way to set 0xF7.
  Not probing other SMU messages (undocumented, minimal checking). Core 3 stays fenced in Linux (never started by Linux;
  IPI shorthands stay disabled while a present CPU was never booted, so it gets no broadcast IPIs).
- The stricter bc250-online-cpus stays installed (same behaviour for 16/12 CPUs + APIC 6/7 post-check); old copy at
  /usr/local/bin/bc250-online-cpus.bak-core3off; 'core3-off.sh undo' restores it. Verify its journal line after the next 8-core boot.
