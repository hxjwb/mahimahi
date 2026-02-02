#!/usr/bin/env bash
set -euo pipefail

tmpdir="$(mktemp -d)"
trap 'rm -rf "$tmpdir"' EXIT

trace_up="$tmpdir/uplink.trace"
trace_down="$tmpdir/downlink.trace"
cat > "$trace_up" <<'EOF'
1
2
3
4
EOF
cp "$trace_up" "$trace_down"

config="$tmpdir/link_queue.conf"
cat > "$config" <<'EOF'
delay_ms=7
loss_start_ms=10
loss_duration_ms=5
loss_ratio=0.25
EOF

uplog="$tmpdir/uplink.log"
downlog="$tmpdir/downlink.log"

if ! command -v mm-link >/dev/null 2>&1; then
  echo "mm-link not found in PATH. Please install or build it first." >&2
  exit 1
fi

mm-link "$trace_up" "$trace_down" \
  --once \
  --link-config="$config" \
  --uplink-log="$uplog" \
  --downlink-log="$downlog" \
  -- /bin/true

rg -q "link_queue params: delay_ms=7 loss_start_ms=10 loss_duration_ms=5 loss_ratio=0.25" "$uplog"
rg -q "link_queue params: delay_ms=7 loss_start_ms=10 loss_duration_ms=5 loss_ratio=0.25" "$downlog"

echo "OK: link_queue config applied."
