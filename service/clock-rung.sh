#!/usr/bin/env bash
# One rung of the GPU clock ladder on Qwen4 stock (plan phase 2). Changes ONLY the live governor
# range, on the governor's existing voltage curve, and always restores the limits.json daily ceiling on exit.
# Usage: clock-rung.sh 1175|1500|1700|1850|2000
set -euo pipefail
cd "$(dirname "$(realpath "$0")")"
mhz=${1:-}
case $mhz in 1175|1500|1700|1850|2000) ;; *) echo "Usage: $0 1175|1500|1700|1850|2000" >&2; exit 2 ;; esac
[[ $(cat /sys/devices/system/cpu/online) == 0-5,8-15 ]] || { echo "CPU fence changed" >&2; exit 1; }
if systemctl --user is-active --quiet bc250-qwen4; then echo "Stop the service first (qwen stop)" >&2; exit 1; fi

ceiling() { busctl --system get-property com.cyanskillfish.Governor /com/cyanskillfish/Governor/Range/Current \
            com.cyanskillfish.Governor.Range Max | awk '{print $2}'; }
restore() { cyan-skillfish-performance-mode --range 1000 "$(python3 -c 'import json;print(json.load(open("limits.json"))["gpu_ceiling_mhz"])')" >/dev/null; echo "Governor restored to 1000-$(ceiling) MHz"; }
trap restore EXIT

since=$(date '+%Y-%m-%d %H:%M:%S')
cyan-skillfish-performance-mode --range 1000 "$mhz" >/dev/null
[[ $(ceiling) == "$mhz" ]] || { echo "Governor reports $(ceiling), expected $mhz" >&2; exit 1; }
echo "== rung $mhz MHz from $since"

common=(-t 8 --prefill-chunk 512 --prompt-file tests/long_context_story_prompt.txt --ctx-start 2048 --ctx-max 4096
        --step-mul 2 --ctx-alloc 4352 --gen-tokens 128 --warmup)
python3 -B tune-bench.py "r$mhz-plain" stock -- "${common[@]}"
sleep 3
python3 -B tune-bench.py "r$mhz-mtp" stock -- "${common[@]}" --mtp --mtp-draft 2 --mtp-margin 0
sleep 3
# Greedy text must be byte-identical at every rung: a clock change alters no arithmetic.
python3 -B tune-bench.py "r$mhz-text" stock --bin q36 -- -t 8 --ctx 2048 --nothink -n 96 --prompt-file ../runs/lookup-prompt.txt
sleep 3
python3 -B tune-bench.py "r$mhz-textmtp" stock --bin q36 -- -t 8 --ctx 2048 --nothink -n 128 \
    --mtp --mtp-draft 2 --mtp-margin 0 --prompt-file ../runs/code-prompt.txt

echo "== kernel messages since $since (RA24/UFW filtered)"
journalctl -k --since "$since" --no-pager -o short-monotonic | grep -v -E 'RA24|UFW BLOCK' |
    grep -i -E 'amdgpu|drm|gpu|ring|timeout|fault|reset|mce|machine check|oom|hung|fence|clocksource|watchdog|error' || echo "(none)"
