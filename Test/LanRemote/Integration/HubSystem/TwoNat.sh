#!/usr/bin/env bash
# Run inside a disposable network+mount namespace containing a test-only Docker daemon.
set -euo pipefail
Bundle=$(realpath "$1"); Probe=$(realpath "$2"); Work=$3
if [[ $(readlink /proc/self/ns/net) == "$(readlink /proc/1/ns/net)" ]] || [[ $(id -u) != 0 ]]; then
    echo 'Use a disposable root network namespace for this topology.' >&2; exit 2
fi
umask 077
mkdir "$Work"
Work=$(realpath "$Work"); cd "$Work"
Pool=$(mktemp -d ./credentials-XXXXXX); Pool=$(realpath "$Pool")
Tag=${Pool: -6}; Prefix="lr$Tag"; Server=198.18.98.1; Network=lrtest${Tag,,}
Ids=(); Namespaces=(); Ports=(); HostPid=; ProjectStarted=false
Compose=(docker compose -p "$Network" --env-file "$Work/config/compose.env" -f "$Bundle/compose.yaml")
Cleanup() {
    if [[ -n $HostPid ]]; then kill "$HostPid" 2>/dev/null || true; wait "$HostPid" 2>/dev/null || true; fi
    if $ProjectStarted; then "${Compose[@]}" logs --no-color >"$Work/compose.log" 2>&1 || true; "${Compose[@]}" down >/dev/null 2>&1 || true; fi
    for Namespace in "${Namespaces[@]}"; do ip netns del "$Namespace" || true; done
    for Port in "${Ports[@]}"; do ip link del "$Port" 2>/dev/null || true; done
    find "$Pool" -maxdepth 1 -type f -delete
    rmdir "$Pool"
}
trap Cleanup EXIT
for Role in host viewer; do
    openssl req -x509 -nodes -newkey ec -pkeyopt ec_paramgen_curve:P-256 -days 1 -subj "/CN=$Role" -addext "subjectAltName=DNS:$Role" \
      -out "$Pool/$Role.pem" -keyout "$Pool/$Role.key" 2>/dev/null
    ids+=(--device "$(openssl x509 -in "$Pool/$Role.pem" -outform DER | sha256sum | cut -d ' ' -f1)")
done
python3 - "$Bundle/deployment.example.json" "$Server" "${Ids[@]}" <<'PY'
import json, sys
from pathlib import Path
Config = json.loads(Path(sys.argv[1]).read_text())
Config.update(certificate_name='hub.local', public_ipv4=sys.argv[2], listen_ipv4=sys.argv[2], devices=sys.argv[4::2],
              accounts=True, guest_admission='invite')
Path('deployment.json').write_text(json.dumps(Config))
PY
python3 "$Bundle/configure.py" --directory "$Work/config" --settings "$Work/deployment.json"
cp "$Work/config/identity/server.pem" "$Pool/server.pem"
chmod u+x "$Bundle/bin/lanremote-hub"
"$Bundle/bin/lanremote-hub" --config "$Work/config/hub.conf" --admin invite-account > "$Pool/account-invite"
"$Bundle/bin/lanremote-hub" --config "$Work/config/hub.conf" --admin invite-guest > "$Pool/guest-invite"
python3 -c 'import secrets; print(secrets.token_hex(20).encode().hex())' > "$Pool/account-password"
sed -i -e 's/^LANREMOTE_UID=.*/LANREMOTE_UID=65534/' -e 's/^LANREMOTE_GID=.*/LANREMOTE_GID=65534/' "$Work/config/compose.env"
chown -R 65534:65534 "$Work/config"
docker load -i "$Bundle/images.tar.gz"
ProjectStarted=true
"${Compose[@]}" up -d --no-build
"${Compose[@]}" ps

for Side in 1 2; do
    Client=${Prefix}c$Side; Gateway=${Prefix}g$Side; Uplink=${Prefix}u$Side
    ip netns add "$Client"; Namespaces+=("$Client"); ip netns add "$Gateway"; Namespaces+=("$Gateway")
    ip link add "$Uplink" type veth peer name wan netns "$Gateway"; Ports+=("$Uplink")
    ip link set "$Uplink" master public0; ip link set "$Uplink" up
    ip -n "$Gateway" link add lan type veth peer name eth0 netns "$Client"
    ip -n "$Gateway" addr add "198.18.98.1${Side}/24" dev wan; ip -n "$Gateway" addr add "10.82.$Side.1/24" dev lan
    ip -n "$Client" addr add "10.82.$Side.2/24" dev eth0
    for Interface in wan lan lo; do ip -n "$Gateway" link set "$Interface" up; done
    ip -n "$Client" link set lo up; ip -n "$Client" link set eth0 up
    ip -n "$Client" route add default via "10.82.$Side.1"
    ip netns exec "$Gateway" sysctl -qw net.ipv4.ip_forward=1
    ip netns exec "$Gateway" iptables -t nat -A POSTROUTING -o wan -j MASQUERADE
    ip netns exec "$Gateway" iptables -P FORWARD DROP
    ip netns exec "$Gateway" iptables -A FORWARD -i wan -o lan -m conntrack --ctstate ESTABLISHED,RELATED -j ACCEPT
    ip netns exec "$Gateway" iptables -A FORWARD -i lan -o wan -d "$Server" -p tcp --dport 443 -j ACCEPT
    ip netns exec "$Gateway" iptables -A FORWARD -i lan -o wan -d "$Server" -p udp --dport 3478 -j ACCEPT
done
for Combination in legacy:udp account:udp legacy:tls guest:tls; do
    Protocol=${Combination%:*}; Mode=${Combination#*:}; Label="$Protocol-$Mode"
    if [[ $Combination == legacy:tls ]]; then
        for Side in 1 2; do ip netns exec "${Prefix}g$Side" iptables -D FORWARD -i lan -o wan -d "$Server" -p udp --dport 3478 -j ACCEPT; done
    fi
    ip netns exec "${Prefix}c1" "$Probe" -fixture "$Pool" -role host -protocol "$Protocol" -mode "$Mode" >"$Work/host-$Label.log" 2>&1 & HostPid=$!
    for Attempt in $(seq 1 120); do [[ -f "$Pool/listening-$Label" ]] && break; kill -0 "$HostPid"; sleep .1; done
    ip netns exec "${Prefix}c2" "$Probe" -fixture "$Pool" -role viewer -protocol "$Protocol" -mode "$Mode" >"$Work/viewer-$Label.log" 2>&1
    wait "$HostPid"; HostPid=
    cat "$Work/host-$Label.log" "$Work/viewer-$Label.log"
    for Side in 1 2; do ip netns exec "${Prefix}g$Side" iptables-save -c >"$Work/gateway-$Side-$Label.rules"; done
    # A zero-lifetime Refresh can remain in coturn's asynchronous deletion queue.
    sleep 3
done
echo 'Two independent source-NAT routers verified. Both clients use only outbound TCP 443 in the TLS run.'
