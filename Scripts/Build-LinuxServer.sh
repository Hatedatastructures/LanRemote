#!/usr/bin/env bash
# Native build on an amd64 Linux system with the development and runtime packages installed.
set -euo pipefail
Repo=$(cd "$(dirname "$0")/.." && pwd)
Version=$(sed -nE 's/^project\(lanremote_hub VERSION ([0-9]+\.[0-9]+\.[0-9]+) .*$/\1/p' "$Repo/Services/Hub/CMakeLists.txt")
[[ -n "$Version" ]] || { echo 'Could not determine the Hub release version.' >&2; exit 2; }
Output=${1:-"$Repo/out/server-linux"}
if (($#)); then shift; fi
Turn=${LR_LINUX_TURNSERVER:-$(command -v turnserver || true)}
[[ -x "$Turn" ]] || { echo 'Set LR_LINUX_TURNSERVER or install coturn.' >&2; exit 2; }
ImageArgs=()
if [[ -n ${LR_LINUX_DEBS:-} ]]; then ImageArgs+=(--debs "$LR_LINUX_DEBS"); fi
if [[ -n ${LR_LINUX_SYSROOT:-} ]]; then ImageArgs+=(--sysroot "$LR_LINUX_SYSROOT"); fi
mkdir -p "$Output"
Output=$(cd "$Output" && pwd)
[[ $(uname -m) == x86_64 ]] || { echo 'Linux amd64 is required.' >&2; exit 2; }
Build="$Output/HubBuild"
cmake -S "$Repo/Services/Hub" -B "$Build" -DCMAKE_BUILD_TYPE=Release \
    ${LR_BOOST_INCLUDE:+"-DHUB_BOOST_INCLUDE_DIR=$LR_BOOST_INCLUDE"} "$@"
cmake --build "$Build" --parallel "${CMAKE_BUILD_PARALLEL_LEVEL:-2}"
ctest --test-dir "$Build" --no-tests=error --output-on-failure
install -s -m 0755 "$Build/lanremote-hub" "$Output/lanremote-hub"
python3 "$Repo/Scripts/Make-LinuxImages.py" --hub "$Output/lanremote-hub" --turn "$Turn" \
    --notices "$Output/licenses" --output "$Output/images.tar.gz" --version "$Version" "${ImageArgs[@]}"
