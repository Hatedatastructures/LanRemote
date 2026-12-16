"""Run the portable H.264 viewer and synthetic host on the same IPv4 loopback."""
from pathlib import Path
import subprocess
import sys
import tempfile


def run(probe, state_only):
    with tempfile.TemporaryDirectory(prefix="lanremote-viewer-") as folder:
        if state_only:
            (Path(folder) / "state-only").touch()
        host = subprocess.Popen([probe, "--synthetic-host", folder, "127.0.0.1"])
        try:
            subprocess.run([probe, folder, "127.0.0.1", "8", "1"], timeout=55, check=True)
            if host.wait(timeout=10) != 0 or not (Path(folder) / "input-seen").is_file():
                raise RuntimeError("the synthetic host did not confirm input")
        finally:
            if host.poll() is None:
                host.kill()
                host.wait()


if __name__ == "__main__":
    run(Path(sys.argv[1]).resolve(strict=True), sys.argv[2:] == ["--state-only"])
