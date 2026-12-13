"""Alternate two native OpenSSL builds on the same 16 KiB AEAD workload."""
import argparse
import csv
import hashlib
import os
from pathlib import Path
import statistics
import subprocess


def Main():
    Args = argparse.ArgumentParser(description=__doc__)
    for Key in ("baseline", "candidate", "output"):
        Args.add_argument("--" + Key, type=Path, required=True)
    Opt = Args.parse_args()
    Opt.output.mkdir(parents=True, exist_ok=False)
    Builds = {"before": Opt.baseline.resolve(), "after": Opt.candidate.resolve()}
    Rows = []
    for Name, Root in Builds.items():
        Lib = Root / "bin/libcrypto-3-x64.dll"
        Details = subprocess.check_output([Root / "bin/openssl.exe", "version", "-a"], text=True)
        (Opt.output / (Name + "-build.txt")).write_text(Details + "\nlibcrypto SHA-256 " + hashlib.sha256(Lib.read_bytes()).hexdigest() + "\n")
    for Pair in range(1, 4):
        Order = list(Builds) if Pair % 2 else list(reversed(Builds))
        for Cipher in ("aes-128-gcm", "aes-256-gcm"):
            for Name in Order:
                Binary = Builds[Name] / "bin"
                Env = os.environ.copy()
                Env["PATH"] = os.pathsep.join((str(Binary), str(Path(os.environ["SystemRoot"]) / "System32")))
                Result = subprocess.run([Binary / "openssl.exe", "speed", "-seconds", "2", "-elapsed", "-aead",
                                         "-evp", Cipher, "-bytes", "16384", "-mr"], env=Env, text=True,
                                        stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=20)
                (Opt.output / f"{Pair}-{Cipher}-{Name}.log").write_text(Result.stdout)
                Result.check_returncode()
                Records = [Line for Line in Result.stdout.splitlines() if Line.startswith("+F:")]
                if len(Records) != 1:
                    raise RuntimeError("expected one machine-readable OpenSSL speed record")
                Rows.append((Pair, Cipher, Name, float(Records[0].rsplit(":", 1)[1])))
    with (Opt.output / "aes-gcm.csv").open("w", newline="") as F:
        Writer = csv.writer(F)
        Writer.writerow(("pair", "cipher", "variant", "bytes_per_second"))
        Writer.writerows(Rows)
    for Cipher in ("aes-128-gcm", "aes-256-gcm"):
        for Name in Builds:
            print(Cipher, Name, round(statistics.median(Row[3] for Row in Rows if Row[1:3] == (Cipher,Name)) / 1e6, 2), "MB/s")


if __name__ == "__main__":
    Main()
