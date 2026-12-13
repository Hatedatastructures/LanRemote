"""Package the source tree, release instructions and acceptance evidence."""
import hashlib
import os
import re
from pathlib import Path
from tempfile import NamedTemporaryFile
from zipfile import ZIP_DEFLATED, ZipFile


def Main():
    Root = Path(__file__).resolve().parents[1]
    Manifest = (Root / "Apps/CrossPlatform/pubspec.yaml").read_text(encoding="utf-8-sig")
    Release = re.search(r"^version: ([0-9]+\.[0-9]+\.[0-9]+)(?:\+[0-9]+)?\s*$", Manifest, re.MULTILINE)
    if Release is None:
        raise ValueError("Could not determine the source release from pubspec.yaml")
    Version = Release[1]
    Destination = Root / "dist/source"
    Destination.mkdir(parents=True, exist_ok=True)
    Archive = Destination / f"LanRemote-{Version}-source.zip"
    Inputs = [Root / Name for Name in ("AGENTS.md", "CMakeLists.txt", "CMakePresets.json", "README.md", ".gitignore", ".clang-format")]
    if (Root / "LICENSE").is_file():
        Inputs.append(Root / "LICENSE")
    Excluded = {"obj", "generated files", "__pycache__", ".vs", ".git", ".dart_tool", ".widget_preview",
                "ephemeral", ".symlinks", ".plugin_symlinks", ".gradle", "deriveddata", "pods"}
    Binaries = {".user", ".pyc", ".exe", ".dll", ".so", ".dylib", ".lib", ".obj", ".pdb",
                ".o", ".a", ".zip", ".deb", ".apk", ".aab", ".pkg", ".dmg", ".ipa", ".gz"}
    for Parent in ("Apps", "Include", "Src", "Test", "Services", "Scripts", "Packaging", "Docs"):
        if not (Root / Parent).is_dir():
            raise FileNotFoundError(Root / Parent)
        # Acceptance records use build directories for the compiler and test logs they link to.
        Ignored = Excluded if Parent == "Docs" else Excluded | {"build"}
        for Directory, Children, Files in os.walk(Root / Parent):
            Folder = Path(Directory)
            Children[:] = sorted(Name for Name in Children
                                 if Name.casefold() not in Ignored and not (Folder / Name).is_symlink())
            Inputs.extend(File for File in map(Folder.joinpath, Files)
                          if File.suffix.casefold() not in Binaries and not File.is_symlink())
    with NamedTemporaryFile(dir=Destination, prefix=f"LanRemote-{Version}-", suffix=".tmp", delete=False) as Temp:
        Staged = Path(Temp.name)
    try:
        with ZipFile(Staged, "w", ZIP_DEFLATED) as Output:
            for File in sorted(Inputs):
                Output.write(File, f"LanRemote-{Version}/" + File.relative_to(Root).as_posix())
        with ZipFile(Staged) as Output:
            if Output.testzip():
                raise ValueError("Source ZIP failed its CRC check")
        Digest = hashlib.sha256(Staged.read_bytes()).hexdigest()
        Staged.replace(Archive)
        Archive.with_suffix(".zip.sha256").write_text(f"{Digest}  {Archive.name}\n", encoding="ascii")
        print(f"{len(Inputs)} source and evidence files, SHA-256 {Digest}")
    finally:
        Staged.unlink(missing_ok=True)


if __name__ == "__main__":
    Main()
