#!/bin/bash
# Group ipsc of urfd-ng's e2e suite (E2E_RUN_ipsc), on the host in urfd-ng's tests/e2e with the
# stack up (run_all.sh does both), in the manner of tools/obp_run.sh and tools/obp_peers.sh:
#   run_ipsc.sh <stack>          1 when tests failed
# 1. builds the image ipsc-dmrlink (Dockerfile.dmrlink: DMRlink at its pinned commit)
# 2. starts DMRlink's playback.py as IPSC peer 123456 at .41 of the stack's network
# 3. runs test_ipsc.py in the runner, while a helper here sends urfd-a the SIGHUP that
#    test_reload_keeps_sessions asks for (the runner cannot signal urfd-a)
# 4. stops DMRlink
# Logs: out/stacks/<stack>/ipsc/logs/dmrlink.log and urfd-a.log (the tests read urfd-a's),
# results: out/results/ipsc/.
cd "${E2E_ROOT:-$(pwd)}" || exit 1
name=${1:-$E2E_STACK}
[ -n "$name" ] || { echo "usage: $0 <stack>"; exit 1; }
here=${E2E_DIR:-$(cd "$(dirname "$0")" && pwd)}
# the plugin's directory under plugins/, as the runner mounts it (/e2e/plugins/<dir>)
plugin=$(basename "$(dirname "$(dirname "$here")")")
proj="e2e-$name"; dir="out/stacks/$name/ipsc"; tag=${E2E_TAG:-latest}
net=$(cat "out/stacks/$name/net") || exit 1
img="ipsc-dmrlink:$tag"
dl="$proj-ipsc-dmrlink"
# sed in place on one file (-i.bak and rm: the form BSD and GNU sed both take)
sedi() { sed -i.bak "$1" "$2" && rm -f "$2.bak"; }

echo "--- ipsc: building $img"
docker build -q -t "$img" -f "$here/Dockerfile.dmrlink" "$here/dmrlink" >/dev/null || exit 1

rm -rf "$dir"; mkdir -p "$dir/logs" "$dir/dmrlink" out/results/ipsc
cp "$here/dmrlink/dmrlink.cfg" "$dir/dmrlink/"
sedi "s/172\.30\.0\./$net./g" "$dir/dmrlink/dmrlink.cfg"
since=$(date -u +%Y-%m-%dT%H:%M:%SZ)
: > "$dir/logs/urfd-a.log"
(tools/follow_log.sh "$dir/logs/urfd-a.log" --since "$since" "$proj-urfd-a-1" &)
docker rm -f "$dl" >/dev/null 2>&1
docker run -d --name "$dl" --network "${proj}_e2e" --ip "$net.41" \
    -v "$(pwd)/$dir/dmrlink:/cfg:ro" "$img" >/dev/null || exit 1
: > "$dir/logs/dmrlink.log"
(tools/follow_log.sh "$dir/logs/dmrlink.log" "$dl" &)

# the reload helper: test_ipsc.py writes the ini fragment to apply as reload.request,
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

# DMRlink has registered (it logs the master's reply) before the tests start
for i in $(seq 1 30); do
    grep -q "Registration response (we requested reg) from the Master" "$dir/logs/dmrlink.log" 2>/dev/null && break
    sleep 1
done

rc=0
./stack.sh exec "$name" env IPSC_STACK="$name" \
    pytest -q "/e2e/plugins/$plugin/test_ipsc.py" -p no:cacheprovider || rc=1

kill "$watcher" 2>/dev/null; wait "$watcher" 2>/dev/null
docker rm -f "$dl" >/dev/null 2>&1
exit $rc
