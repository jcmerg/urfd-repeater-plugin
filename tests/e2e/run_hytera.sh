#!/bin/bash
# Group hytera of urfd-ng's e2e suite (E2E_RUN_hytera), on the host in urfd-ng's tests/e2e with
# the stack up (run_all.sh does both), as run_ipsc.sh:
#   run_hytera.sh <stack>          1 when tests failed
# 1. builds the image hytera-sim (Dockerfile.hytera, context the plugin's tests/) and copies
#    RYSEN's captures (tests/vectors/hytera/*.hex) into tests/e2e/vectors-hytera/ (git ignored,
#    removed at the end): the runner mounts only tests/e2e, at /e2e/plugins/<dir>
# 2. starts the playback repeater 123458 (Q0APB) at .42 of the stack's network
# 3. waits until urfd-a's log shows its login, so that it holds the first port pair
# 4. runs test_hytera.py in the runner (HYTERA_VECTORS points at the copied captures), while a
#    helper here applies the ini fragments the tests ask for to urfd-a's urfd.ini and sends
#    urfd-a SIGHUP (the runner cannot signal urfd-a)
# 5. stops the playback repeater
# Logs: out/stacks/<stack>/hytera/logs/hytera-sim.log and urfd-a.log (the tests read both),
# results: out/results/hytera/.
cd "${E2E_ROOT:-$(pwd)}" || exit 1
name=${1:-$E2E_STACK}
[ -n "$name" ] || { echo "usage: $0 <stack>"; exit 1; }
here=${E2E_DIR:-$(cd "$(dirname "$0")" && pwd)}
# the plugin's directory under plugins/, as the runner mounts it (/e2e/plugins/<dir>)
plugin=$(basename "$(dirname "$(dirname "$here")")")
proj="e2e-$name"; dir="out/stacks/$name/hytera"; tag=${E2E_TAG:-latest}
net=$(cat "out/stacks/$name/net") || exit 1
img="hytera-sim:$tag"
sim="$proj-hytera-sim"
vec="$here/vectors-hytera"

cleanup() {
    [ -n "$watcher" ] && { kill "$watcher" 2>/dev/null; wait "$watcher" 2>/dev/null; }
    docker rm -f "$sim" >/dev/null 2>&1
    rm -rf "$vec"
}
trap cleanup EXIT

echo "--- hytera: building $img"
docker build -q -t "$img" -f "$here/Dockerfile.hytera" "$here/.." >/dev/null || exit 1

rm -rf "$vec"; mkdir -p "$vec"
cp "$here/../vectors/hytera/"*.hex "$vec/" || exit 1

rm -rf "$dir"; mkdir -p "$dir/logs" out/results/hytera
since=$(date -u +%Y-%m-%dT%H:%M:%SZ)
: > "$dir/logs/urfd-a.log"
(tools/follow_log.sh "$dir/logs/urfd-a.log" --since "$since" "$proj-urfd-a-1" &)
docker rm -f "$sim" >/dev/null 2>&1
docker run -d --name "$sim" --network "${proj}_e2e" --ip "$net.42" "$img" \
    --master "$net.10" --id 123458 --callsign Q0APB >/dev/null || exit 1
: > "$dir/logs/hytera-sim.log"
(tools/follow_log.sh "$dir/logs/hytera-sim.log" "$sim" &)

# the reload helper: test_hytera.py writes the ini fragment to apply as reload.request,
# this applies it to urfd-a's urfd.ini (tools/ini_patch.py), sends SIGHUP and answers
# with reload.done
req="$dir/reload.request"; done_="$dir/reload.done"
(
    trap 'exit 0' TERM
    while :; do
        if [ -f "$req" ]; then
            python3 -I tools/ini_patch.py "out/stacks/$name/config/urfd-a/urfd.ini" "$req" &&
                docker exec "$proj-urfd-a-1" pkill -HUP -x urfd
            echo "$?" > "$done_.tmp"; mv "$done_.tmp" "$done_"
            rm -f "$req"
        fi
        sleep 0.5
    done
) &
watcher=$!

# the playback repeater has registered (urfd-a announces it after its RDAC identity)
for i in $(seq 1 30); do
    grep -q "Hytera: repeater 123458 registered from" "$dir/logs/urfd-a.log" 2>/dev/null && break
    sleep 1
done

rc=0
./stack.sh exec "$name" env HYTERA_STACK="$name" HYTERA_VECTORS="/e2e/plugins/$plugin/vectors-hytera" \
    HYTERA_SIM_IP="$net.42" pytest -q "/e2e/plugins/$plugin/test_hytera.py" -p no:cacheprovider || rc=1
exit $rc
