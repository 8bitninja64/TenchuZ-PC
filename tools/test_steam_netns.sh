#!/bin/bash
# Steam mode end to end without Steam: two headless Linux copies in separate network
# namespaces (tools/virtual_network.sh), connected by the test transport (net/steam.h
# TENCHU_STEAM_FAKE). The host creates a System Link game, the guest searches and joins it
# through the bridge (virtual 127.64.x.x addresses). Run as root in WSL or Linux:
#   bash tools/test_steam_netns.sh [runtime dir] [game module]
# Needs a disc folder or image at ./game and a save in ~/.local/share/TenchuZRecomp/content.
set -euo pipefail
root=$(cd "$(dirname "$0")/.." && pwd)
runtime=${1:-$HOME/tenchu-linux/build}
module=${2:-$runtime/tenchu_game.so}
out=$root/build/multiplayer/steam-netns
content=${TENCHU_TEST_CONTENT:-$HOME/.local/share/TenchuZRecomp/content}
[ -x "$runtime/TenchuZ" ] || { echo "No runtime at $runtime" >&2; exit 1; }
[ -f "$module" ] || { echo "No game module at $module" >&2; exit 1; }
[ -d "$content" ] || { echo "No save at $content" >&2; exit 1; }
ip netns list | grep -q tenchu-vhost || bash "$root/tools/virtual_network.sh" create
declare -A ns=([host]=tenchu-vhost [guest]=tenchu-vguest)
declare -A ip=([host]=10.203.0.1 [guest]=10.203.0.2)
declare -A id=([host]=1 [guest]=2)
declare -A other=([host]=guest [guest]=host)
for side in host guest; do
    d=$out/$side
    mkdir -p "$d/user"
    cp "$runtime/TenchuZ" "$d/"
    cp -L "$runtime"/lib*.so* "$d/" 2>/dev/null || true
    touch "$d/portable.txt"
    [ -d "$d/user/content" ] || cp -R "$content" "$d/user/content"
    rm -f "$d/user/TenchuZ.log"
    printf '[game]\nupdate_check=false\nlanguage=en\n[display]\nframe_rate_limit=30\n[graphics]\nmsaa=1\n' > "$d/TenchuZ.ini"
    : > "$d/control.txt"
    o=${other[$side]}
    (
        cd "$d"
        export TENCHU_SYSTEM_LINK=1 TENCHU_NET_MODE=steam TENCHU_NET_NAME=$side
        export TENCHU_STEAM_FAKE=${id[$side]} TENCHU_STEAM_FAKE_BIND=${ip[$side]}
        export TENCHU_STEAM_FAKE_PEERS="${id[$o]}:$o@${ip[$o]}"
        export TENCHU_MODULE=$module TENCHU_CONTROL=$d/control.txt TENCHU_HEADLESS=1
        export TENCHU_TRACE=${TENCHU_TRACE:-net,xam} TENCHU_FRAME_RATE=30 TENCHU_SKIP_MOVIES=1 TENCHU_NO_UPDATE_CHECK=1
        export LD_LIBRARY_PATH=$d
        nohup ip netns exec "${ns[$side]}" ./TenchuZ "$root/game" > "$d/run.log" 2>&1 < /dev/null &
        echo $! > "$d/pid"
    )
done
sleep 12
# The runtime logs to user/TenchuZ.log (portable copies).
grep -h "\[steam\]\|\[presence\]\|\[net\] multiplayer" "$out"/{host,guest}/user/TenchuZ.log || true
# Menus as in build/multiplayer/nav-{host,guest}.txt: host creates, guest searches and joins.
cat "$root/build/multiplayer/nav-host.txt" >> "$out/host/control.txt"
printf 'mp players\nwait 60000\nmp players\nquit\n' >> "$out/host/control.txt"
sleep 8
cat "$root/build/multiplayer/nav-guest.txt" >> "$out/guest/control.txt"
printf 'press a\nwait 3000\npress a\nwait 20000\nmp players\nwait 15000\nquit\n' >> "$out/guest/control.txt"
for i in $(seq 1 60); do
    sleep 5
    alive=0
    for side in host guest; do kill -0 "$(cat "$out/$side/pid")" 2>/dev/null && alive=1; done
    [ $alive = 0 ] && break
done
for side in host guest; do kill -9 "$(cat "$out/$side/pid")" 2>/dev/null || true; done
for side in host guest; do
    echo "== $side"
    grep -E "\[(steam|presence)\]|mp player|\[net\] (connect|accept|discovery recv)|FATAL" "$out/$side/user/TenchuZ.log" | head -30 || true
done
sleep 1
bash "$root/tools/virtual_network.sh" delete || true
for side in host guest; do
    echo "$side game datagrams (UDP 11000) after the join: sent $(grep -c '\[netpack\] send' "$out/$side/user/TenchuZ.log" || true), received $(grep -c '\[netpack\] recv' "$out/$side/user/TenchuZ.log" || true)"
done
