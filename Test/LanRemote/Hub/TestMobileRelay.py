"""Run the Flutter mobile client and real Windows receiver through a disposable pinned Hub."""
import os
from contextlib import ExitStack
from pathlib import Path
import socket
import subprocess
import sys
import tempfile

from TestV2 import Fixture, PortFor, Process, WaitPort


def media_ports():
    for _ in range(30):
        with ExitStack() as ports:
            first = PortFor(socket.SOCK_DGRAM)
            if first > 65504:
                continue
            try:
                for port in range(first, first + 32):
                    channel = ports.enter_context(socket.socket(type=socket.SOCK_DGRAM))
                    channel.bind(("127.0.0.1", port))
            except OSError:
                continue
            return first
    raise RuntimeError("no isolated UDP relay port range available")


def main():
    hub, openssl, native_fixture, flutter, workspace = map(Path, sys.argv[1:6])
    turn = Path(sys.argv[6]).resolve() if len(sys.argv) == 7 else None
    with tempfile.TemporaryDirectory(prefix="lanremote-mobile-hub-") as directory:
        test = Fixture(Path(directory), hub.resolve(), openssl.resolve())
        udp = PortFor(socket.SOCK_DGRAM) if turn else None
        with test.Run(Enrollment=True, TurnUdpPort=udp), ExitStack() as runtime:
            if turn:
                root = Path(directory)
                (root / "turn.allow").touch(exist_ok=True)
                first = media_ports()
                config = root / "turn.conf"
                config.write_text(f"listen_ip=127.0.0.1\npublic_ip=127.0.0.1\nudp_port={udp}\n"
                                  f"turn_tcp_port={test.Backend}\nmin_port={first}\nmax_port={first+31}\n"
                                  "turn_secret_file=secret\ndevices=turn.allow\nmax_mbps=0\n"
                                  "max_connections=8\nuser_quota=4\ncredential_ttl=600\n")
                child = runtime.enter_context(Process([turn, "--config", config], root, "turn"))
                WaitPort(test.Backend, child)
            prefix = f"LRH2:127.0.0.1:{test.Port}:{test.Fp['server']}:"
            environment = dict(os.environ, LR_MOBILE_FILE_FIXTURE=str(native_fixture.resolve()))
            for role in ("HOST", "CALLER"):
                invitation = test.Admin("invite-device", "mobile-" + role.lower())
                environment["LR_TEST_MOBILE_" + role + "_ENROLL"] = prefix + invitation
            entry = "test/mobile_desktop_test.dart" if turn else "test/mobile_files_test.dart"
            return subprocess.run([str(flutter.resolve()), "test", "--no-pub", "--reporter", "expanded", entry],
                                  cwd=workspace, env=environment).returncode


if __name__ == "__main__":
    sys.exit(main())

