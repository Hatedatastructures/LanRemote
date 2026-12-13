"""Build a docker-load archive from native amd64 Linux outputs and their shared libraries."""
import argparse
import gzip
import hashlib
import io
import json
from pathlib import Path
import re
import subprocess
import tarfile
import tempfile


def Command(*Args):
    return subprocess.check_output(Args, text=True).strip()


def Put(Tar, Name, Content, Mode=0o644):
    Entry = tarfile.TarInfo(Name)
    Entry.mode = Mode
    Entry.size = len(Content)
    Tar.addfile(Entry, io.BytesIO(Content))


def LinkedFiles(Executable, ContainerPath):
    Output = Command('ldd', Executable)
    if 'not found' in Output or 'x86-64' not in Command('file', '-L', Executable):
        raise RuntimeError(f'incomplete or incompatible Linux binary: {Executable}')
    Files = {ContainerPath: Executable}
    for Line in Output.splitlines():
        Match = re.search(r'(?:(\S+)\s+=>\s+|^\s*)(/\S+)\s+\(0x', Line)
        if Match:
            Original = Path(Match[2])
            Library = Match[1] or Original.name
            Target = 'lib64/' + Library if Library.startswith('ld-linux') else 'usr/lib/x86_64-linux-gnu/' + Library
            Files[Target] = Original
    return Files


class Notices:
    def __init__(Self, Packaged, Sysroot, Output):
        Self.Files = {}
        Self.Origins = {}
        Self.Sysroot = Sysroot
        Self.Output = Output
        if Packaged:
            for Archive in Packaged.glob('*.deb'):
                Package = Command('dpkg-deb', '-f', Archive, 'Package')
                if Package != 'coturn' and not Package.startswith('lib'):
                    continue
                Version = Command('dpkg-deb', '-f', Archive, 'Version')
                Source = Command('dpkg-deb', '-f', Archive, 'Source') or Package
                for Line in Command('dpkg-deb', '-c', Archive).splitlines():
                    File = re.search(r' \./(\S+)', Line)
                    if File:
                        Self.Files[File[1]] = Package
                Self.Origins[Package] = (Version, Source)

    def Owner(Self, Path):
        Path = Path.resolve()
        if Self.Sysroot and Path.is_relative_to(Self.Sysroot):
            return Self.Files[str(Path.relative_to(Self.Sysroot))]
        for Name in (str(Path), str(Path).removeprefix('/usr')):
            Result = subprocess.run(['dpkg-query', '-S', Name], text=True, capture_output=True)
            if Result.returncode == 0:
                Package = Result.stdout.split(': ', 1)[0].split(':')[0]
                Self.Origins[Package] = (Command('dpkg-query', '-W', '-f=${Version}', Package),
                                         Command('dpkg-query', '-W', '-f=${source:Package} (${source:Version})', Package))
                return Package
        raise RuntimeError(f'package provenance missing: {Path}')

    def Add(Self, Tar, Packages):
        for Package in sorted(Packages):
            Relative = Path('usr/share/doc') / Package / 'copyright'
            Copyright = Self.Sysroot / Relative if Self.Sysroot else Path('/') / Relative
            if not Copyright.is_file():
                Copyright = Path('/') / Relative
            Content = Copyright.read_bytes()
            Put(Tar, str(Relative), Content)
            (Self.Output / (Package + '-copyright')).write_bytes(Content)
        # Ubuntu copyright files refer to these standard texts by their filesystem path.
        for License in sorted(Path('/usr/share/common-licenses').iterdir()):
            if License.is_file():
                Put(Tar, 'usr/share/common-licenses/' + License.name, License.read_bytes())
                (Self.Output / ('common-' + License.name)).write_bytes(License.read_bytes())
        return {P: Self.Origins[P] for P in sorted(Packages)}


def Build(Args):
    Args.notices.mkdir(parents=True, exist_ok=True)
    Provenance = Notices(Args.debs, Args.sysroot, Args.notices)
    Manifest, Inventory = [], {}
    with tempfile.TemporaryDirectory() as Temp, Args.output.open('wb') as Raw, gzip.GzipFile(fileobj=Raw, mode='wb', mtime=0, compresslevel=3) as Zipfile, tarfile.open(fileobj=Zipfile, mode='w|') as Archive:
        for Name, Binary, Target in [('lanremote-hub', Args.hub, 'usr/local/bin/lanremote-hub'), ('lanremote-coturn', Args.turn, 'usr/bin/turnserver')]:
            Layer = Path(Temp) / (Name + '.tar')
            with tarfile.open(Layer, 'w', format=tarfile.GNU_FORMAT) as Fs:
                Owners = set()
                for Destination, Original in sorted(LinkedFiles(Binary, Target).items()):
                    Put(Fs, Destination, Original.read_bytes(), 0o755)
                    if Original != Args.hub:
                        Owners.add(Provenance.Owner(Original))
                Inventory[Name] = Provenance.Add(Fs, Owners)
                Tmp = tarfile.TarInfo('tmp'); Tmp.type = tarfile.DIRTYPE; Tmp.mode = 0o1777; Fs.addfile(Tmp)
                Put(Fs, 'etc/passwd', b'nobody:x:65534:65534:nobody:/tmp:/sbin/nologin\n')
                Put(Fs, 'etc/group', b'nogroup:x:65534:\n')
            Contents = Layer.read_bytes()
            Digest = hashlib.sha256(Contents).hexdigest()
            Cfg = json.dumps({'architecture':'amd64','os':'linux','config':{'User':'65534:65534','Entrypoint':['/'+Target],
                'Env':['PATH=/usr/local/bin:/usr/bin:/bin']}, 'rootfs':{'type':'layers','diff_ids':['sha256:'+Digest]},
                'history':[{'created_by':'LanRemote Linux release'}]}, separators=(',', ':')).encode()
            ConfigName = hashlib.sha256(Cfg).hexdigest()+'.json'
            LayerName = Digest+'/layer.tar'
            Put(Archive, ConfigName, Cfg); Put(Archive, LayerName, Contents)
            Manifest.append({'Config':ConfigName,'Layers':[LayerName],'RepoTags':[Name+':'+Args.version]})
        Put(Archive, 'manifest.json', json.dumps(Manifest).encode())
    (Args.notices / 'ubuntu-packages.json').write_text(json.dumps(Inventory, indent=2)+'\n')


def Verify(ImageArchive, Version):
    with tarfile.open(ImageArchive, 'r:gz') as Archive:
        Files = {Entry.name for Entry in Archive.getmembers() if Entry.isfile()}
        with Archive.extractfile('manifest.json') as File:
            Manifest = json.load(File)
        if not isinstance(Manifest, list) or any(not isinstance(Item, dict) for Item in Manifest):
            raise ValueError('invalid Docker archive manifest')
        Expected = [f'lanremote-coturn:{Version}', f'lanremote-hub:{Version}']
        Tags = [Item.get('RepoTags') for Item in Manifest]
        if (len(Tags) != len(Expected)
                or any(not isinstance(Tag, list) or len(Tag) != 1 for Tag in Tags)
                or sorted(str(Tag[0]) for Tag in Tags) != Expected):
            raise ValueError(f'expected Docker archive tags {Expected}, found {Tags}')
        for Image in Manifest:
            Layers = Image.get('Layers')
            if (not isinstance(Layers, list) or not Layers
                    or any(not isinstance(Name, str) or Name not in Files
                           for Name in [Image.get('Config'), *Layers])):
                raise ValueError(f'missing config or layer for {Image["RepoTags"][0]}')


if __name__ == '__main__':
    Parser = argparse.ArgumentParser(description=__doc__)
    Mode = Parser.add_mutually_exclusive_group(required=True)
    Mode.add_argument('--output', type=Path)
    Mode.add_argument('--check-archive', type=Path, help='Verify the Docker archive before packaging')
    for Option in ('hub', 'turn', 'notices'):
        Parser.add_argument('--'+Option, type=Path)
    Parser.add_argument('--debs', type=Path, help='Verified Ubuntu packages extracted into the staged sysroot')
    Parser.add_argument('--sysroot', type=Path)
    Parser.add_argument('--version', help='Image tag, defaults to the Hub source version')
    Args = Parser.parse_args()
    if Args.version is None:
        Project = Path(__file__).resolve().parents[1] / 'Services/Hub/CMakeLists.txt'
        Match = re.search(r'^project\(lanremote_hub VERSION (\d+\.\d+\.\d+) ', Project.read_text(), re.M)
        if not Match:
            Parser.error('could not determine the Hub release version')
        Args.version = Match[1]
    if not re.fullmatch(r'[0-9]+\.[0-9]+\.[0-9]+', Args.version):
        Parser.error('--version must have the form major.minor.patch')
    if Args.check_archive:
        try:
            Verify(Args.check_archive, Args.version)
        except (OSError, EOFError, tarfile.TarError, KeyError, ValueError) as Error:
            Parser.exit(1, f'{Args.check_archive}: {Error}\n')
    else:
        if not (Args.hub and Args.turn and Args.notices):
            Parser.error('--output requires --hub, --turn and --notices')
        if bool(Args.debs) != bool(Args.sysroot):
            Parser.error('--debs and --sysroot must be specified together')
        if Args.sysroot:
            Args.sysroot = Args.sysroot.resolve()
        Build(Args)
