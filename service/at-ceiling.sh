#!/usr/bin/env bash
# Run one command under a temporary live governor ceiling, then restore the limits.json daily ceiling.
# Usage: at-ceiling.sh 1500|1700|1850|2000 -- command args...
set -euo pipefail
cd "$(dirname "$(realpath "$0")")"
mhz=${1:-}; shift || true
case $mhz in 1175|1500|1700|1850|2000) ;; *) echo "Usage: $0 1175|1500|1700|1850|2000 -- cmd" >&2; exit 2 ;; esac
[[ ${1:-} == -- ]] && shift
[[ $(cat /sys/devices/system/cpu/online) == 0-5,8-15 ]] || { echo "CPU fence changed" >&2; exit 1; }
if systemctl --user is-active --quiet bc250-qwen4; then
    echo "Stop bc250-qwen4 first (~/board_work/llm/qwen stop) before changing the governor ceiling." >&2
    exit 1
fi
ceiling() { busctl --system get-property com.cyanskillfish.Governor /com/cyanskillfish/Governor/Range/Current \
            com.cyanskillfish.Governor.Range Max | awk '{print $2}'; }
restore() { cyan-skillfish-performance-mode --range 1000 "$(python3 -c 'import json;print(json.load(open("limits.json"))["gpu_ceiling_mhz"])')" >/dev/null; echo "Governor restored to 1000-$(ceiling) MHz"; }
trap restore EXIT
since=$(date '+%Y-%m-%d %H:%M:%S')
cyan-skillfish-performance-mode --range 1000 "$mhz" >/dev/null
[[ $(ceiling) == "$mhz" ]] || { echo "Governor reports $(ceiling), expected $mhz" >&2; exit 1; }
"$@"
echo "== kernel messages since $since (RA24/UFW filtered)"
journalctl -k --since "$since" --no-pager -o short-monotonic | grep -v -E 'RA24|UFW BLOCK' |
    grep -i -E 'amdgpu|drm|gpu|ring|timeout|fault|reset|mce|machine check|oom|hung|fence|clocksource|watchdog|error' || echo "(none)"
