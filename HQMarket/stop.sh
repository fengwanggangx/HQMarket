#!/usr/bin/env bash
set -euo pipefail

fail() {
    printf '停止失败：%s\n' "$*" >&2
    exit 1
}

if (( $# != 0 )); then
    fail "用法：bash stop.sh"
fi

root=$(cd -- "$(dirname -- "$0")" && pwd -P)
for tool in flock pgrep; do
    command -v "$tool" >/dev/null || fail "缺少命令 $tool"
done

exec 9<"$root/exec" || fail "无法打开启停锁"
flock 9 || fail "无法获取启停锁"

matches() {
    local executable
    executable=$(readlink "/proc/$1/exe" 2>/dev/null) || return 1
    executable=${executable% (deleted)}
    [[ $executable == "$root/exec/debug/HQMarket.out" ||
       $executable == "$root/exec/release/HQMarket.out" ]]
}

pids=()
for pid in $(pgrep -x HQMarket.out); do
    if matches "$pid"; then
        if kill -TERM "$pid" 2>/dev/null; then
            pids+=("$pid")
        elif matches "$pid"; then
            fail "无法终止 PID $pid"
        fi
    fi
done

deadline=$((SECONDS + 15))
for pid in "${pids[@]}"; do
    while matches "$pid"; do
        (( SECONDS < deadline )) || fail "等待 PID $pid 退出超时"
        sleep 1
    done
done

printf 'ok!\n'
