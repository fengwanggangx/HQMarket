#!/usr/bin/env bash
set -euo pipefail

fail() {
    printf '启动失败：%s\n' "$*" >&2
    exit 1
}

mode=${1:-release}
if (( $# > 1 )) || [[ $mode != debug && $mode != release ]]; then
    fail "用法：bash run.sh [debug|release]"
fi

root=$(cd -- "$(dirname -- "$0")" && pwd -P)
for tool in flock pgrep; do
    command -v "$tool" >/dev/null || fail "缺少命令 $tool"
done

exec 9<"$root/exec" || fail "无法打开启停锁"
flock 9 || fail "无法获取启停锁"

for pid in $(pgrep -x HQMarket.out); do
    executable=$(readlink "/proc/$pid/exe" 2>/dev/null) || continue
    case ${executable% (deleted)} in
        "$root/exec/debug/HQMarket.out"|"$root/exec/release/HQMarket.out")
            fail "进程已存在（PID $pid）"
            ;;
    esac
done

cd -- "$root/exec/$mode" || fail "找不到 $mode 运行目录"
workdir=$(pwd -P)
binary="$workdir/HQMarket.out"
config=ini/system.ini

[[ -x $binary ]] || fail "找不到可执行文件 $binary"
[[ -r $config ]] || fail "无法读取 $workdir/$config"
command -v curl >/dev/null || fail "缺少命令 curl"

http_port=$(awk '
    { sub(/\r$/, "") }
    /^[[:space:]]*\[/ { system_section = ($0 ~ /^[[:space:]]*\[System\][[:space:]]*$/) }
    system_section && /^[[:space:]]*http_port[[:space:]]*=/ {
        sub(/^[^=]*=[[:space:]]*/, "")
        sub(/[[:space:];#].*$/, "")
        print
        exit
    }
' "$config")
[[ $http_port =~ ^[1-9][0-9]{0,4}$ ]] && (( http_port <= 65535 )) ||
    fail "$config 的 [System] http_port 无效"

health_url="http://127.0.0.1:$http_port/health"
healthy() {
    local response
    response=$(curl --noproxy '*' --fail --silent --max-time 2 "$health_url") &&
        [[ $response =~ \"status\"[[:space:]]*:[[:space:]]*\"ok\" ]]
}

if curl --noproxy '*' --silent --max-time 2 --output /dev/null "$health_url"; then
    fail "HTTP 端口 $http_port 已有服务响应"
fi

mkdir -p logs || fail "无法创建 $workdir/logs"
log=$(mktemp "$workdir/logs/run.XXXXXX.log") || fail "无法创建启动日志"
export LD_LIBRARY_PATH="$root/libs/$mode:$root/runtime/python/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
nohup "$binary" </dev/null >"$log" 2>&1 9>&- &
pid=$!

deadline=$((SECONDS + 60))
while (( SECONDS < deadline )); do
    if ! kill -0 "$pid" 2>/dev/null; then
        status=0
        wait "$pid" || status=$?
        tail -n 20 -- "$log" >&2
        fail "$mode HQMarket 已退出，退出码 $status，日志 $log"
    fi
    if healthy && kill -0 "$pid" 2>/dev/null; then
        printf 'ok!\n'
        exit 0
    fi
    sleep 1
done

kill -TERM "$pid" 2>/dev/null || true
tail -n 20 -- "$log" >&2
fail "60 秒内健康检查未通过，已请求终止 PID $pid，日志 $log"
