"""Check ELF load order and release flattening against generated Linux packaging inputs."""
from hashlib import sha256
from itertools import permutations
from pathlib import Path
from random import Random
from subprocess import run
from tempfile import TemporaryDirectory

import yaml


def link_order(repo):
    script = (repo / "Scripts/Build-LinuxWorkspace.sh").read_text(encoding="utf-8")
    start = script.index("if [[ $Dependencies")
    guard = script[start:script.index("\nfi", start) + 3]
    gcc, engine = "libgcc_s.so.1", "libflutter_linux_gtk.so"
    cases = 0
    libraries = [gcc, engine, "libgtk-3.so.0", "libstdc++.so.6"]
    for length in range(len(libraries) + 1):
        for needed in permutations(libraries, length):
            lines = "\n".join(f"(NEEDED) Shared library: [{name}]" for name in needed)
            expected = gcc in needed and engine in needed and needed.index(gcc) < needed.index(engine)
            result = run(["bash", "-eu", "-c", "Dependencies=$1\n" + guard, "guard", lines],
                         capture_output=True)
            assert result.returncode == (0 if expected else 1), needed
            cases += 1
    print(f"{cases} generated ELF dependency lists passed")


def main():
    repo = Path(__file__).resolve().parents[3]
    link_order(repo)
    workflow = repo / ".github/workflows/release.yml"
    steps = yaml.safe_load(workflow.read_text(encoding="utf-8"))["jobs"]["publish"]["steps"]
    [script] = [step["run"] for step in steps if step.get("name", "").startswith("Flatten release assets")]
    rng = Random(8116)
    for trial in range(16):
        with TemporaryDirectory() as directory:
            root = Path(directory)
            expected = {}
            for extension in ["msi", "zip", "apk", "deb", "tar.gz"]:
                for i in range(1 + rng.randrange(3)):
                    folder = root / "release-assets" / ("nested/" * rng.randrange(6)) / "test files"
                    folder.mkdir(parents=True, exist_ok=True)
                    name = f"fixture {trial}-{i}.{extension}"
                    data = rng.randbytes(rng.randrange(1024))
                    (folder / name).write_bytes(data)
                    expected[name] = sha256(data).hexdigest()
                    (folder / (name + ".sha256")).write_text(expected[name])
            (root / "release-assets/ignore.log").write_text("not an asset")
            run(["bash", "-eo", "pipefail", "-c", script], cwd=root, check=True, capture_output=True)
            output = root / "publish-files"
            manifest = (output / "SHA256SUMS.txt").read_text().splitlines()
            assert sorted(manifest) == sorted(f"{digest}  {name}" for name, digest in expected.items())
            assert set(p.name for p in output.iterdir()) == (
                set(expected) | {n + ".sha256" for n in expected} | {"SHA256SUMS.txt"})
            for name, digest in expected.items():
                assert sha256((output / name).read_bytes()).hexdigest() == digest
                assert (output / (name + ".sha256")).read_text() == digest
    print("16 generated release trees passed")


if __name__ == "__main__":
    main()
