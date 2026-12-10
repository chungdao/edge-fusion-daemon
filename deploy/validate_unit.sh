#!/usr/bin/env bash
#
# validate_unit.sh — pre-shipment readiness check for an edge-fusion unit.
#
# Run this on the target Linux device (or pipe it over SSH) after it has been
# imaged and provisioned. It checks four areas:
#
#   network  default route, gateway reachability, DNS, fleet endpoints
#   memory   /proc/meminfo thresholds and headroom over the service MemoryMax
#   systemd  unit installed/enabled/active, restart loop detection, memory use
#   udp      telemetry datagrams actually arriving on the telemetry port
#
# Exit codes: 0 = all checks passed (warnings allowed unless --strict)
#             1 = at least one check failed
#             2 = usage error
#
# Examples:
#   sudo deploy/validate_unit.sh
#   sudo deploy/validate_unit.sh --report /var/log/edge-fusion/validation.txt
#   FLEET_HOSTS="10.0.0.5 fleet.example.com" deploy/validate_unit.sh --strict
#   ssh unit-042 'sudo bash -s -- --skip network' < deploy/validate_unit.sh

set -uo pipefail

# ---------------------------------------------------------------------------
# Tunables (override via environment)
# ---------------------------------------------------------------------------
SERVICE_NAME="${SERVICE_NAME:-edge-fusion.service}"

# Network
PING_TARGETS="${PING_TARGETS:-}"            # extra hosts to ping; gateway is always tried
FLEET_HOSTS="${FLEET_HOSTS:-}"              # hosts that must resolve via DNS
FLEET_TCP_ENDPOINTS="${FLEET_TCP_ENDPOINTS:-}"  # "host:port host:port" that must accept TCP
PING_COUNT="${PING_COUNT:-3}"
NET_TIMEOUT_SEC="${NET_TIMEOUT_SEC:-3}"

# Memory (/proc/meminfo)
MIN_MEM_TOTAL_MB="${MIN_MEM_TOTAL_MB:-1024}"
MIN_MEM_AVAIL_MB="${MIN_MEM_AVAIL_MB:-512}"
MIN_MEM_AVAIL_PCT="${MIN_MEM_AVAIL_PCT:-20}"
MAX_SWAP_USED_PCT="${MAX_SWAP_USED_PCT:-50}"

# systemd
MIN_SERVICE_UPTIME_SEC="${MIN_SERVICE_UPTIME_SEC:-15}"
MAX_RESTARTS="${MAX_RESTARTS:-0}"
RESTART_OBSERVE_SEC="${RESTART_OBSERVE_SEC:-12}"  # > WatchdogSec so a missed watchdog shows up
MAX_SERVICE_MEM_PCT="${MAX_SERVICE_MEM_PCT:-80}"  # of the unit's MemoryMax

# UDP telemetry
TELEMETRY_HOST="${TELEMETRY_HOST:-127.0.0.1}"
TELEMETRY_PORT="${TELEMETRY_PORT:-9090}"
COLLECTOR_HEALTHZ_URL="${COLLECTOR_HEALTHZ_URL:-http://127.0.0.1:8080/healthz}"
UDP_TIMEOUT_SEC="${UDP_TIMEOUT_SEC:-5}"
MAX_DAEMON_RSS_KB="${MAX_DAEMON_RSS_KB:-200000}"

# ---------------------------------------------------------------------------
# Output helpers
# ---------------------------------------------------------------------------
PASS_COUNT=0
WARN_COUNT=0
FAIL_COUNT=0
STRICT=0
SKIP=""
REPORT=""

if [[ -t 1 ]]; then
    C_GREEN=$'\e[32m'; C_YELLOW=$'\e[33m'; C_RED=$'\e[31m'; C_BOLD=$'\e[1m'; C_RESET=$'\e[0m'
else
    C_GREEN=""; C_YELLOW=""; C_RED=""; C_BOLD=""; C_RESET=""
fi

pass()    { PASS_COUNT=$((PASS_COUNT + 1)); printf '  %s[PASS]%s %s\n' "$C_GREEN" "$C_RESET" "$*"; }
warn()    { WARN_COUNT=$((WARN_COUNT + 1)); printf '  %s[WARN]%s %s\n' "$C_YELLOW" "$C_RESET" "$*"; }
fail()    { FAIL_COUNT=$((FAIL_COUNT + 1)); printf '  %s[FAIL]%s %s\n' "$C_RED" "$C_RESET" "$*"; }
info()    { printf '  [INFO] %s\n' "$*"; }
section() { printf '\n%s== %s ==%s\n' "$C_BOLD" "$*" "$C_RESET"; }
have()    { command -v "$1" >/dev/null 2>&1; }
skipped() { [[ " $SKIP " == *" $1 "* ]]; }

# Extract a flat numeric JSON field: json_num '{"a":12}' a -> 12
json_num() { grep -o "\"$2\":[0-9]*" <<<"$1" | head -n1 | cut -d: -f2; }

usage() {
    sed -n '3,22p' "$0" | sed 's/^# \{0,1\}//'
    cat <<EOF

Options:
  --skip LIST     comma-separated sections to skip (network,memory,systemd,udp)
  --strict        treat warnings as failures
  --report FILE   also write the full output to FILE
  -h, --help      show this help
EOF
}

while [[ $# -gt 0 ]]; do
    case "$1" in
        --skip)   SKIP="${2:-}"; SKIP="${SKIP//,/ }"; shift 2 ;;
        --strict) STRICT=1; shift ;;
        --report) REPORT="${2:-}"; [[ -n "$REPORT" ]] || { usage; exit 2; }; shift 2 ;;
        -h|--help) usage; exit 0 ;;
        *) echo "unknown argument: $1" >&2; usage >&2; exit 2 ;;
    esac
done

if [[ -n "$REPORT" ]]; then
    mkdir -p "$(dirname "$REPORT")" || exit 2
    # Strip colour codes from the report file; keep them on the terminal.
    exec > >(tee >(sed 's/\x1b\[[0-9;]*m//g' >"$REPORT")) 2>&1
fi

# ---------------------------------------------------------------------------
# Unit identity (goes into the shipping record)
# ---------------------------------------------------------------------------
section "Unit identity"
info "timestamp:  $(date -u +%Y-%m-%dT%H:%M:%SZ)"
info "hostname:   $(hostname 2>/dev/null || cat /proc/sys/kernel/hostname)"
info "machine-id: $(cat /etc/machine-id 2>/dev/null || echo unknown)"
info "kernel:     $(uname -srm)"
if [[ -r /etc/os-release ]]; then
    # shellcheck disable=SC1091
    info "os:         $(. /etc/os-release && echo "${PRETTY_NAME:-unknown}")"
fi

if [[ "$(uname -s)" != "Linux" ]]; then
    fail "not a Linux host ($(uname -s)); this script must run on the target unit"
    exit 1
fi
[[ $EUID -eq 0 ]] || info "not running as root; journal and some systemd details may be hidden"

# ---------------------------------------------------------------------------
# Network reachability
# ---------------------------------------------------------------------------
check_network() {
    section "Network reachability"

    local gw iface
    if have ip; then
        read -r gw iface < <(ip -4 route show default 2>/dev/null \
            | awk '/^default/ {for (i=1;i<=NF;i++) {if ($i=="via") g=$(i+1); if ($i=="dev") d=$(i+1)} print g, d; exit}')
    fi
    if [[ -n "${gw:-}" ]]; then
        pass "default route via $gw (dev $iface)"
    else
        fail "no IPv4 default route"
    fi

    if [[ -n "${iface:-}" && -r "/sys/class/net/$iface/operstate" ]]; then
        local state
        state="$(cat "/sys/class/net/$iface/operstate")"
        if [[ "$state" == "up" ]]; then pass "link $iface is up"; else fail "link $iface operstate=$state"; fi
    fi

    local targets="${gw:-} $PING_TARGETS" t
    if have ping; then
        for t in $targets; do
            if ping -c "$PING_COUNT" -W "$NET_TIMEOUT_SEC" "$t" >/dev/null 2>&1; then
                pass "ping $t"
            else
                fail "ping $t (no reply within ${NET_TIMEOUT_SEC}s)"
            fi
        done
    elif [[ -n "${targets// /}" ]]; then
        warn "ping not installed; skipped ICMP checks for: $targets"
    fi

    local h
    for h in $FLEET_HOSTS; do
        if getent hosts "$h" >/dev/null 2>&1; then
            pass "DNS resolves $h -> $(getent hosts "$h" | awk '{print $1; exit}')"
        else
            fail "DNS cannot resolve $h"
        fi
    done

    local ep host port
    for ep in $FLEET_TCP_ENDPOINTS; do
        host="${ep%:*}"; port="${ep##*:}"
        if timeout "$NET_TIMEOUT_SEC" bash -c ">/dev/tcp/$host/$port" 2>/dev/null; then
            pass "TCP connect $host:$port"
        else
            fail "TCP connect $host:$port"
        fi
    done

    if [[ -z "$PING_TARGETS$FLEET_HOSTS$FLEET_TCP_ENDPOINTS" ]]; then
        info "no FLEET_HOSTS / FLEET_TCP_ENDPOINTS / PING_TARGETS set; only gateway was checked"
    fi
}

# ---------------------------------------------------------------------------
# Memory (/proc/meminfo)
# ---------------------------------------------------------------------------
meminfo_kb() { awk -v k="$1:" '$1 == k {print $2; exit}' /proc/meminfo; }

check_memory() {
    section "Memory (/proc/meminfo)"

    if [[ ! -r /proc/meminfo ]]; then
        fail "/proc/meminfo not readable"
        return
    fi

    local total avail swap_total swap_free
    total="$(meminfo_kb MemTotal)"
    avail="$(meminfo_kb MemAvailable)"
    swap_total="$(meminfo_kb SwapTotal)"
    swap_free="$(meminfo_kb SwapFree)"

    if [[ -z "$avail" ]]; then
        fail "MemAvailable missing from /proc/meminfo (kernel < 3.14?)"
        return
    fi

    local total_mb=$((total / 1024)) avail_mb=$((avail / 1024)) avail_pct=$((avail * 100 / total))

    if (( total_mb >= MIN_MEM_TOTAL_MB )); then
        pass "MemTotal ${total_mb} MB >= ${MIN_MEM_TOTAL_MB} MB"
    else
        fail "MemTotal ${total_mb} MB < ${MIN_MEM_TOTAL_MB} MB (wrong SKU or RAM not detected?)"
    fi

    if (( avail_mb >= MIN_MEM_AVAIL_MB )); then
        pass "MemAvailable ${avail_mb} MB >= ${MIN_MEM_AVAIL_MB} MB"
    else
        fail "MemAvailable ${avail_mb} MB < ${MIN_MEM_AVAIL_MB} MB"
    fi

    if (( avail_pct >= MIN_MEM_AVAIL_PCT )); then
        pass "MemAvailable ${avail_pct}% >= ${MIN_MEM_AVAIL_PCT}%"
    else
        fail "MemAvailable ${avail_pct}% < ${MIN_MEM_AVAIL_PCT}%"
    fi

    if (( swap_total > 0 )); then
        local swap_used_pct=$(( (swap_total - swap_free) * 100 / swap_total ))
        if (( swap_used_pct <= MAX_SWAP_USED_PCT )); then
            pass "swap used ${swap_used_pct}% <= ${MAX_SWAP_USED_PCT}%"
        else
            warn "swap used ${swap_used_pct}% > ${MAX_SWAP_USED_PCT}% (memory pressure at idle)"
        fi
    else
        info "no swap configured"
    fi

    # The unit caps the daemon with MemoryMax; make sure the box can actually give it that.
    local unit_max
    unit_max="$(systemctl show -p MemoryMax --value "$SERVICE_NAME" 2>/dev/null || true)"
    if [[ "$unit_max" =~ ^[0-9]+$ ]]; then
        if (( avail * 1024 > unit_max )); then
            pass "MemAvailable covers $SERVICE_NAME MemoryMax ($((unit_max / 1048576)) MB)"
        else
            fail "MemAvailable ${avail_mb} MB below $SERVICE_NAME MemoryMax ($((unit_max / 1048576)) MB)"
        fi
    fi
}

# ---------------------------------------------------------------------------
# systemd service health
# ---------------------------------------------------------------------------
unit_prop() { systemctl show -p "$1" --value "$SERVICE_NAME" 2>/dev/null; }

check_systemd() {
    section "systemd service ($SERVICE_NAME)"

    if ! have systemctl || [[ ! -d /run/systemd/system ]]; then
        fail "systemd is not running as init on this host"
        return
    fi

    local load_state
    load_state="$(unit_prop LoadState)"
    if [[ "$load_state" != "loaded" ]]; then
        fail "unit not installed (LoadState=${load_state:-unknown}); copy deploy/edge-fusion.service to /etc/systemd/system/"
        return
    fi
    pass "unit loaded from $(unit_prop FragmentPath)"

    local exec_path
    exec_path="$(unit_prop ExecStart | grep -o 'path=[^ ;]*' | head -n1 | cut -d= -f2)"
    if [[ -n "$exec_path" ]]; then
        if [[ -x "$exec_path" ]]; then pass "binary present: $exec_path"; else fail "binary missing or not executable: $exec_path"; fi
    fi

    local enabled
    enabled="$(systemctl is-enabled "$SERVICE_NAME" 2>/dev/null || true)"
    if [[ "$enabled" == "enabled" ]]; then
        pass "enabled at boot"
    else
        fail "not enabled at boot (is-enabled=$enabled); run: systemctl enable $SERVICE_NAME"
    fi

    local active sub
    active="$(unit_prop ActiveState)"; sub="$(unit_prop SubState)"
    if [[ "$active" == "active" && "$sub" == "running" ]]; then
        pass "active (running), MainPID=$(unit_prop MainPID)"
    else
        fail "state is $active ($sub), result=$(unit_prop Result)"
        return
    fi

    # Uptime since the unit last entered 'active'.
    local entered_us now_us up_sec
    entered_us="$(unit_prop ActiveEnterTimestampMonotonic)"
    now_us="$(awk '{printf "%d", $1 * 1000000}' /proc/uptime)"
    if [[ "$entered_us" =~ ^[0-9]+$ ]] && (( entered_us > 0 )); then
        up_sec=$(( (now_us - entered_us) / 1000000 ))
        if (( up_sec >= MIN_SERVICE_UPTIME_SEC )); then
            pass "service uptime ${up_sec}s >= ${MIN_SERVICE_UPTIME_SEC}s"
        else
            warn "service uptime only ${up_sec}s; recently (re)started"
        fi
    fi

    # Restart loop detection: sample NRestarts across a window longer than WatchdogSec.
    local r0 r1
    r0="$(unit_prop NRestarts)"
    if [[ "$r0" =~ ^[0-9]+$ ]]; then
        info "observing for ${RESTART_OBSERVE_SEC}s to detect restart loops..."
        sleep "$RESTART_OBSERVE_SEC"
        r1="$(unit_prop NRestarts)"
        if (( r1 > r0 )); then
            fail "restart loop: NRestarts went $r0 -> $r1 in ${RESTART_OBSERVE_SEC}s (watchdog timeout or crash)"
        elif (( r1 > MAX_RESTARTS )); then
            warn "NRestarts=$r1 since boot (> $MAX_RESTARTS) but stable during observation"
        else
            pass "NRestarts=$r1, stable during ${RESTART_OBSERVE_SEC}s observation"
        fi
    else
        warn "NRestarts not reported by this systemd version"
    fi

    local mem_cur mem_max
    mem_cur="$(unit_prop MemoryCurrent)"; mem_max="$(unit_prop MemoryMax)"
    if [[ "$mem_cur" =~ ^[0-9]+$ && "$mem_max" =~ ^[0-9]+$ ]]; then
        local pct=$((mem_cur * 100 / mem_max))
        if (( pct <= MAX_SERVICE_MEM_PCT )); then
            pass "cgroup memory $((mem_cur / 1048576)) MB / $((mem_max / 1048576)) MB (${pct}%)"
        else
            warn "cgroup memory at ${pct}% of MemoryMax; risk of OOM kill"
        fi
    fi

    if have journalctl; then
        local errs
        errs="$(journalctl -u "$SERVICE_NAME" -p err --since "-10min" -q --no-pager 2>/dev/null | wc -l)"
        if (( errs == 0 )); then
            pass "no err-level journal entries in the last 10 min"
        else
            warn "$errs err-level journal entries in the last 10 min (journalctl -u $SERVICE_NAME -p err)"
        fi
    fi
}

# ---------------------------------------------------------------------------
# UDP telemetry delivery
# ---------------------------------------------------------------------------

# Print one datagram received on host:port, or nothing on timeout.
capture_udp() {
    local host="$1" port="$2" secs="$3"
    if have python3; then
        python3 - "$host" "$port" "$secs" <<'PY' 2>/dev/null
import socket, sys
host, port, secs = sys.argv[1], int(sys.argv[2]), float(sys.argv[3])
s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
s.bind((host, port))
s.settimeout(secs)
try:
    data, _ = s.recvfrom(4096)
    sys.stdout.write(data.decode("utf-8", "replace"))
except socket.timeout:
    pass
PY
    elif have socat; then
        timeout "$secs" socat -u "UDP-RECV:$port,bind=$host" - 2>/dev/null | head -c 4096
    else
        return 2
    fi
}

http_get() {
    if have curl; then
        curl -fsS --max-time "$NET_TIMEOUT_SEC" "$1" 2>/dev/null
    elif have wget; then
        wget -qO- -T "$NET_TIMEOUT_SEC" "$1" 2>/dev/null
    else
        return 2
    fi
}

udp_port_bound() {
    have ss && ss -Hlun "sport = :$1" 2>/dev/null | grep -q .
}

validate_health_packet() {
    local pkt="$1" uptime rss
    uptime="$(json_num "$pkt" uptime_sec)"
    rss="$(json_num "$pkt" rss_kb)"
    if [[ -z "$uptime" || -z "$rss" ]]; then
        fail "health packet missing uptime_sec/rss_kb: $pkt"
        return
    fi
    pass "health packet well-formed (uptime_sec=$uptime rss_kb=$rss)"
    if (( rss > 0 && rss <= MAX_DAEMON_RSS_KB )); then
        pass "daemon RSS ${rss} KB <= ${MAX_DAEMON_RSS_KB} KB"
    elif (( rss == 0 )); then
        warn "daemon reports rss_kb=0 (/proc/self/statm unreadable?)"
    else
        fail "daemon RSS ${rss} KB > ${MAX_DAEMON_RSS_KB} KB"
    fi
    local ld cd
    ld="$(json_num "$pkt" lidar_dropped)"; cd="$(json_num "$pkt" camera_dropped)"
    if (( ${ld:-0} + ${cd:-0} > 0 )); then
        warn "sensor queues dropping frames (lidar=${ld:-0} camera=${cd:-0}); CPU saturated?"
    fi
}

check_udp() {
    section "UDP telemetry delivery ($TELEMETRY_HOST:$TELEMETRY_PORT)"

    # Mode 1: collector is running -> verify end-to-end through /healthz.
    local h1 h2 u1 u2
    if h1="$(http_get "$COLLECTOR_HEALTHZ_URL")" && [[ -n "$h1" ]]; then
        info "collector reachable at $COLLECTOR_HEALTHZ_URL; checking end-to-end delivery"
        u1="$(json_num "$h1" uptime_sec)"
        sleep "$UDP_TIMEOUT_SEC"
        h2="$(http_get "$COLLECTOR_HEALTHZ_URL")"
        u2="$(json_num "$h2" uptime_sec)"
        if [[ -z "$u2" ]]; then
            fail "collector has received no health telemetry from the daemon"
        elif [[ -n "$u1" ]] && (( u2 > u1 )); then
            pass "collector receiving live telemetry (uptime_sec $u1 -> $u2 over ${UDP_TIMEOUT_SEC}s)"
            local edge
            edge="$(grep -o '"edge_health":{[^}]*}' <<<"$h2")"
            validate_health_packet "${edge#\"edge_health\":}"
        else
            fail "collector telemetry is stale (uptime_sec ${u1:-none} -> $u2 over ${UDP_TIMEOUT_SEC}s)"
        fi
        return
    fi

    # Mode 2: no collector -> listen on the port ourselves and capture a datagram.
    if udp_port_bound "$TELEMETRY_PORT"; then
        fail "UDP :$TELEMETRY_PORT is bound by another process but $COLLECTOR_HEALTHZ_URL is not answering"
        have ss && info "$(ss -Hlunp "sport = :$TELEMETRY_PORT" 2>/dev/null | head -n1)"
        return
    fi

    info "no collector running; listening on $TELEMETRY_HOST:$TELEMETRY_PORT for ${UDP_TIMEOUT_SEC}s"
    local pkt rc
    pkt="$(capture_udp "$TELEMETRY_HOST" "$TELEMETRY_PORT" "$UDP_TIMEOUT_SEC")"; rc=$?
    if (( rc == 2 )); then
        warn "need python3 or socat to capture UDP; install one or run the go-collector"
        return
    fi
    if [[ -z "$pkt" ]]; then
        fail "no telemetry datagram received within ${UDP_TIMEOUT_SEC}s (daemon down or sending elsewhere?)"
        return
    fi
    pass "received datagram: ${pkt:0:120}"

    # The daemon interleaves track packets with a 1 Hz health packet; wait for health if needed.
    if [[ "$pkt" != *'"type":"health"'* ]]; then
        local i
        for ((i = 0; i < 20; i++)); do
            pkt="$(capture_udp "$TELEMETRY_HOST" "$TELEMETRY_PORT" "$UDP_TIMEOUT_SEC")"
            [[ "$pkt" == *'"type":"health"'* ]] && break
        done
    fi
    if [[ "$pkt" == *'"type":"health"'* ]]; then
        validate_health_packet "$pkt"
    else
        fail "no health packet seen (only track packets); 1 Hz health loop not running?"
    fi
}

# ---------------------------------------------------------------------------
# Run
# ---------------------------------------------------------------------------
for s in network memory systemd udp; do
    if skipped "$s"; then
        section "$s"
        info "skipped (--skip)"
        continue
    fi
    case "$s" in
        network) check_network ;;
        memory)  check_memory ;;
        systemd) check_systemd ;;
        udp)     check_udp ;;
    esac
done

section "Summary"
printf '  %d passed, %d warnings, %d failed\n' "$PASS_COUNT" "$WARN_COUNT" "$FAIL_COUNT"

if (( FAIL_COUNT > 0 )) || (( STRICT && WARN_COUNT > 0 )); then
    printf '  %sUNIT NOT READY — do not ship%s\n' "$C_RED" "$C_RESET"
    exit 1
fi
printf '  %sUNIT READY%s\n' "$C_GREEN" "$C_RESET"
exit 0
