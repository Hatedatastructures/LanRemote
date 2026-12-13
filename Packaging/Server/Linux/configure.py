#!/usr/bin/env python3
"""Create a private deployment directory for the hub and the two coturn listeners."""
import argparse
import hashlib
import ipaddress
import json
import os
from pathlib import Path
import re
import secrets
import sqlite3
import ssl
import subprocess
import sys


def Options(Argv=None):
    P = argparse.ArgumentParser(description=__doc__)
    P.add_argument("--directory", required=True, type=Path)
    P.add_argument("--name", required=True)
    P.add_argument("--public-ip", required=True, type=ipaddress.IPv4Address)
    P.add_argument("--publish-ip", type=ipaddress.IPv4Address, default="0.0.0.0")
    P.add_argument("--subnet", type=ipaddress.IPv4Network, default="172.30.201.0/24")
    P.add_argument("--relay-ip", type=ipaddress.IPv4Address, default="172.30.201.2")
    P.add_argument("--hub-listen-address", type=ipaddress.IPv4Address, default="0.0.0.0")
    P.add_argument("--hub-port", type=int, default=8443)
    P.add_argument("--public-hub-port", type=int, default=443)
    P.add_argument("--udp-port", type=int, default=3478)
    P.add_argument("--turn-tcp-port", type=int, default=3479)
    P.add_argument("--min-port", type=int, default=49160)
    P.add_argument("--max-port", type=int, default=49259)
    P.add_argument("--max-mbps", type=int, default=100)
    P.add_argument("--max-connections", type=int, default=64)
    P.add_argument("--user-quota", type=int, default=4)
    P.add_argument("--credential-ttl", type=int, default=600)
    P.add_argument("--ticket-ttl", type=int, default=30)
    P.add_argument("--device", action="append", default=[])
    P.add_argument("--accounts", action="store_true")
    P.add_argument("--guest-admission", choices=("off", "invite", "open"), default="off")
    A = P.parse_args(Argv)
    if not re.fullmatch(r"[a-zA-Z0-9][a-zA-Z0-9.-]{0,252}", A.name):
        P.error("invalid certificate name")
    if A.relay_ip not in A.subnet.hosts() or A.public_ip.is_unspecified or A.public_ip.is_multicast:
        P.error("invalid relay, public address or subnet")
    if A.hub_port == A.turn_tcp_port or not all(0 < N <= 65535 for N in (A.hub_port, A.public_hub_port, A.udp_port, A.turn_tcp_port)):
        P.error("invalid listener ports")
    if not 1024 <= A.min_port < A.max_port <= 65535 or A.min_port <= A.udp_port <= A.max_port or A.max_port - A.min_port >= 16384:
        P.error("invalid UDP relay port range")
    if not 2 <= A.user_quota <= A.max_connections <= 4096 or not 1 <= A.max_mbps <= 100000:
        P.error("invalid TURN quota or bandwidth")
    if not 1 <= A.credential_ttl <= 3600 or not 1 <= A.ticket_ttl <= 120:
        P.error("invalid credential or ticket lifetime")
    if any(not re.fullmatch(r"[a-fA-F0-9]{64}", D) for D in A.device):
        P.error("invalid device certificate SHA-256")
    return A


def WriteLines(Path, Lines):
    Path.write_text("".join(f"{V}\n" for V in Lines), encoding="utf-8")


def Generate(A):
    os.umask(0o077)
    Cfg = A.directory.resolve()
    Cfg.mkdir(mode=0o700, parents=True, exist_ok=False)
    Ident = Cfg / "identity"
    Ident.mkdir()
    (Cfg / "state").mkdir(mode=0o700)
    try:
        ipaddress.IPv4Address(A.name)
        San = "IP"
    except ValueError:
        San = "DNS"
    subprocess.run(["openssl", "req", "-new", "-x509", "-nodes", "-newkey", "ec",
                    "-pkeyopt", "ec_paramgen_curve:P-256", "-sha256", "-days", "365",
                    "-subj", f"/CN={A.name}", "-addext", f"subjectAltName={San}:{A.name}",
                    "-addext", "extendedKeyUsage=serverAuth", "-addext", "basicConstraints=critical,CA:FALSE",
                    "-keyout", str(Ident / "server.key"), "-out", str(Ident / "server.pem")], check=True)
    Pin = hashlib.sha256(ssl.PEM_cert_to_DER_cert((Ident / "server.pem").read_text())).hexdigest()
    Secret = secrets.token_hex(32)
    WriteLines(Ident / "server-pin.sha256", [Pin])
    WriteLines(Ident / "turn.secret", [Secret])
    WriteLines(Ident / "devices.allow", sorted(set(D.lower() for D in A.device)))
    # coturn consults SQLite even for static REST secrets. Its auth threads can
    # race table creation on the first two simultaneous allocations.
    Database = sqlite3.connect(Cfg / "turn.sqlite")
    try:
        Database.executescript(Path(__file__).with_name("coturn-schema.sql").read_text(encoding="utf-8"))
    finally:
        Database.close()
    WriteLines(Cfg / "hub.conf", [
        f"listen_address={A.hub_listen_address}", f"listen_port={A.hub_port}", "cert=identity/server.pem",
        "key=identity/server.key", "devices=identity/devices.allow", "turn_secret_file=identity/turn.secret",
        f"turn_tcp_port={A.turn_tcp_port}", f"turn_udp_port={A.udp_port}",
        f"max_mbps={A.max_mbps}", f"max_connections={A.max_connections}",
        f"credentials_ttl_seconds={A.credential_ttl}", f"ticket_ttl_seconds={A.ticket_ttl}"] +
        (["account_db=state/accounts.sqlite", f"guest_admission={A.guest_admission}"]
         if A.accounts or A.guest_admission != "off" else []))
    Middle = (A.min_port + A.max_port) // 2
    for I, Proto in enumerate(("udp", "tcp")):
        def Share(Total):
            return Total // 2 + (Total % 2 if I == 0 else 0)
        Capacity = Share(A.max_mbps * 125000)
        # Each relayed desktop uses two allocations. Hub TCP capacity also covers
        # registrations, signaling and files, so do not divide media by the hub socket count.
        PerAllocation = min(30000000 // 8, max(1, Capacity // min(2, Share(A.max_connections))))
        WriteLines(Cfg / f"turn-{Proto}.conf", [
            "realm=lanremote", "fingerprint", "use-auth-secret", f"static-auth-secret={Secret}",
            f"listening-ip={A.relay_ip if I == 0 else '127.0.0.1'}",
            f"listening-port={A.udp_port if I == 0 else A.turn_tcp_port}",
            f"relay-ip={A.relay_ip}", f"external-ip={A.public_ip}/{A.relay_ip}",
            f"min-port={A.min_port if I == 0 else Middle+1}", f"max-port={Middle if I == 0 else A.max_port}",
            f"total-quota={Share(A.max_connections)}", f"user-quota={Share(A.user_quota)}",
            f"max-bps={PerAllocation}", f"bps-capacity={Capacity}",
            f"max-allocate-lifetime={min(600, A.credential_ttl)}", "max-allocate-timeout=10", "stale-nonce=300",
            "no-tcp" if I == 0 else "no-udp", "no-tcp-relay", "no-tls", "no-dtls", "no-cli",
            "no-rfc5780", "no-multicast-peers", "no-dynamic-ip-list", "no-dynamic-realms",
            "denied-peer-ip=0.0.0.0-0.255.255.255", "denied-peer-ip=10.0.0.0-10.255.255.255",
            "denied-peer-ip=100.64.0.0-100.127.255.255", "denied-peer-ip=169.254.0.0-169.254.255.255",
            "denied-peer-ip=172.16.0.0-172.31.255.255", "denied-peer-ip=192.168.0.0-192.168.255.255",
            "denied-peer-ip=224.0.0.0-255.255.255.255",
            "relay-threads=1", "no-stdout-log", "simple-log", "log-file=/dev/null",
            f"pidfile=/tmp/lanremote-{Proto}.pid", "userdb=/etc/lanremote/turn.sqlite"])
    # Single-quoted dotenv values preserve literal spaces and dollar signs.
    if any(Ch in str(Cfg) for Ch in "'\r\n"):
        raise ValueError("configuration path contains an unsupported dotenv character")
    WriteLines(Cfg / "compose.env", [
        f"LANREMOTE_CONFIG='{Cfg}'", f"LANREMOTE_UID={os.getuid()}", f"LANREMOTE_GID={os.getgid()}",
        f"LANREMOTE_PUBLISH_IP={A.publish_ip}", f"LANREMOTE_BRIDGE_IP={A.relay_ip}", f"LANREMOTE_SUBNET={A.subnet}",
        f"LANREMOTE_HUB_PORT={A.hub_port}", f"LANREMOTE_PUBLIC_PORT={A.public_hub_port}", f"LANREMOTE_UDP_PORT={A.udp_port}",
        f"LANREMOTE_RELAY_MIN={A.min_port}", f"LANREMOTE_RELAY_MAX={A.max_port}"])
    print(f"Configuration directory {Cfg}\nServer certificate SHA-256 {Pin}")


def DeploymentArgs():
    P = argparse.ArgumentParser(description="Read a shared Linux/Windows deployment JSON.")
    P.add_argument("--directory", required=True)
    P.add_argument("--settings", type=Path, required=True)
    Args = P.parse_args()
    if Args.settings.stat().st_size > 65536:
        P.error("deployment configuration exceeds 64 KiB")
    Cfg = json.loads(Args.settings.read_text(encoding="utf-8-sig"))
    Keys = {"certificate_name":"name", "public_ipv4":"public-ip", "listen_ipv4":"publish-ip",
            "hub_port":"public-hub-port", "udp_port":"udp-port", "turn_tcp_port":"turn-tcp-port",
            "min_port":"min-port", "max_port":"max-port", "max_mbps":"max-mbps",
            "max_connections":"max-connections", "user_quota":"user-quota",
            "credential_ttl_seconds":"credential-ttl", "ticket_ttl_seconds":"ticket-ttl", "guest_admission":"guest-admission"}
    if not isinstance(Cfg, dict) or not {"certificate_name","public_ipv4","devices"} <= Cfg.keys():
        P.error("certificate_name, public_ipv4 and devices are required")
    if Cfg.keys() - (Keys.keys() | {"devices", "accounts"}) or not isinstance(Cfg["devices"], list):
        P.error("unexpected deployment setting or invalid device array")
    Result = ["--directory", Args.directory]
    for Key, Value in Cfg.items():
        if Key == "devices":
            for Device in Value:
                Result.extend(["--device", str(Device)])
        elif Key == "accounts":
            if not isinstance(Value, bool):
                P.error("accounts must be a boolean")
            if Value:
                Result.append("--accounts")
        else:
            Result.extend(["--" + Keys[Key], str(Value)])
    return Result


if __name__ == "__main__":
    Generate(Options(DeploymentArgs() if "--settings" in sys.argv[1:] else None))

