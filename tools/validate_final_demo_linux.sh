#!/usr/bin/env bash
set -euo pipefail

# Linux-only fast orchestration check. This uses one kernel with two network
# namespaces and is deliberately marked as non-physical evidence.
ROOT=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
NS_A="p2p-final-a-$$"
NS_B="p2p-final-b-$$"
VETH_A="p2pfa$$"
VETH_B="p2pfb$$"
OUTPUT=$(mktemp -d "${TMPDIR:-/tmp}/p2p-final-validation.XXXXXX")
A_PID=''

cleanup() {
    set +e
    if [[ -n $A_PID ]]; then
        kill "$A_PID" 2>/dev/null
        wait "$A_PID" 2>/dev/null
    fi
    ip netns del "$NS_A" 2>/dev/null
    ip netns del "$NS_B" 2>/dev/null
}
trap cleanup EXIT INT TERM

[[ $(id -u) -eq 0 ]] || { echo "run as root" >&2; exit 1; }
cd "$ROOT"
make -j2
ip netns add "$NS_A"
ip netns add "$NS_B"
ip link add "$VETH_A" type veth peer name "$VETH_B"
ip link set "$VETH_A" netns "$NS_A"
ip link set "$VETH_B" netns "$NS_B"
ip -n "$NS_A" link set lo up
ip -n "$NS_B" link set lo up
ip -n "$NS_A" addr add 10.247.0.1/24 dev "$VETH_A"
ip -n "$NS_B" addr add 10.247.0.2/24 dev "$VETH_B"
ip -n "$NS_A" link set "$VETH_A" up
ip -n "$NS_B" link set "$VETH_B" up

ip netns exec "$NS_A" python3 tools/final_demo.py machine-a \
    --host-ip 10.247.0.1 --directory "$OUTPUT/a" --skip-build \
    --development-same-host --wave1-at 1 --wave2-at 6 \
    --minimum-large-seconds 2 --small-bytes 1024 --large-bytes 65536 \
    --wave2-delay-ms 270 --control-timeout 60 >"$OUTPUT/a-console.log" 2>&1 &
A_PID=$!

for _ in $(seq 1 100); do
    grep -q "Waiting on control port" "$OUTPUT/a-console.log" 2>/dev/null && break
    kill -0 "$A_PID" 2>/dev/null || { cat "$OUTPUT/a-console.log"; exit 1; }
    sleep 0.1
done

ip netns exec "$NS_B" python3 tools/final_demo.py machine-b \
    --machine-a-ip 10.247.0.1 --directory "$OUTPUT/b" --skip-build \
    --development-same-host --connect-timeout 20 --control-timeout 60 \
    >"$OUTPUT/b-console.log" 2>&1
wait "$A_PID"
A_PID=''

python3 - "$OUTPUT" <<'PY'
import json
from pathlib import Path
import sys
root = Path(sys.argv[1])
a = json.loads((root / "a/machine-a-evidence.json").read_text())
b = json.loads((root / "b/machine-b-evidence.json").read_text())
assert a["status"] == b["status"] == "passed"
assert not a["physical_two_machine"] and not b["physical_two_machine"]
assert len(b["wave1_verified"]) == 6
assert len(b["wave2_verified"]) == 5
assert min(b["large_download_seconds"].values()) >= 2
print("PASS final 13-peer orchestration (local namespace validation only)")
print(f"Temporary validation output: {root}")
PY
