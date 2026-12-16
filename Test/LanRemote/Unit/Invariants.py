"""Executable arithmetic models. See Docs/Invariants.md for assumptions and source links."""
from pathlib import Path
from ipaddress import ip_address
import plistlib
import re

import z3 as z

import InteractionInvariants
import SessionInvariants


def verify(name, domain, claim, *, counterexample=False):
    solver = z.Solver()
    solver.set(timeout=10000)
    solver.add(domain)
    if solver.check() != z.sat:
        raise RuntimeError(f"{name}: empty or undecided domain")
    solver.add(z.Not(claim))
    result = solver.check()
    if result != (z.sat if counterexample else z.unsat):
        detail = solver.model() if result == z.sat else solver.reason_unknown() if result == z.unknown else ""
        raise RuntimeError(f"{name}: {result} {detail}")
    if counterexample:
        print("WITNESS", name, solver.model())
    else:
        print("PROVED", name)


def workspace():
    # 9b1fcd9. Only messages dispatched to the workspace HWND share this namespace.
    root = Path(__file__).resolve().parents[3] / "Apps/CrossPlatform/windows/runner"
    files = ["FlutterWindow.cpp", "WorkspaceBridge.hpp", "Workspace/BridgeState.hpp"]
    source = "\n".join((root / p).read_text(encoding="utf-8") for p in files)
    fields = re.findall(r"constexpr UINT (\w+) = WM_APP \+ (0x[0-9a-fA-F]+|\d+);", source)
    expected = {"TrayMessage", "FinishClosing", "ReceiverNetworkChanged",
                "WorkspaceChanged", "OpenFilePicker", "RunWorkspaceTask"}
    if not expected.issubset(k for k, _ in fields):
        raise RuntimeError("workspace message declarations changed")
    offsets = [z.IntVal(int(value, 0)) for _, value in fields]
    verify("workspace offsets", True, z.And(z.Distinct(*offsets),
           *(z.And(v >= 0, v < 0x4000) for v in offsets)))


def file_picker():
    # Idle, Queued, Showing, Closing, Closed. The owner and the shell pump share one UI thread.
    pending, active, closing, sent = z.Bools("pending active closing sent")
    event = z.Int("event")
    queue, begin, close, finish, failed_post = (event == i for i in range(5))

    def valid(p, a, c, s):
        return z.And(z.Implies(p, z.Not(z.Or(a, c))), s == z.And(c, z.Not(a)))

    available = z.Not(z.Or(pending, active, closing))
    request = z.Or(z.And(queue, available), z.And(pending, z.Not(z.Or(begin, failed_post))))
    showing = z.Or(z.And(begin, pending), z.And(active, z.Not(finish)))
    defer = z.And(close, active)
    exiting = z.Or(closing, defer)
    notify = z.And(finish, active, closing)
    state = z.And(0 <= event, event < 5, valid(pending, active, closing, sent))
    verify("picker ownership preserved", state, valid(request, showing, exiting, z.Or(sent, notify)))
    verify("picker defers owner destruction", z.And(state, close, active),
           z.And(showing, exiting, z.Not(notify)))
    verify("picker close handoff at most once", z.And(state, sent),
           z.Not(z.Or(notify, request, showing)))
    # A nested owner close is possible inside Show. The former callback kept using the service.
    enter, nested, returned, use = z.Ints("enter nested returned use")
    verify("unconditional destruction during a modal loop",
           z.And(enter < nested, nested < returned, returned < use), use < nested, counterexample=True)


def wire_contracts():
    root = Path(__file__).resolve().parents[3]
    cpp = root / "Include/LanRemote"
    app = root / "Apps/CrossPlatform"
    kotlin = app / "android/app/src/main/kotlin/org/lanremote/lanremote"
    java = app / "android/phone-daemon/src/org/lanremote/phonehost/daemon"

    def read(path):
        return path.read_text(encoding="utf-8")

    def fields(text, pattern):
        pairs = re.findall(pattern, text)
        result = {key.replace("_", "").lower(): int(value, 0) for key, value in pairs}
        if len(result) != len(pairs) or len(set(result.values())) != len(pairs):
            raise AssertionError("duplicate message or field")
        return result

    def match(label, reference, values, minimum):
        differences = {k: (reference.get(k), v) for k, v in values.items() if reference.get(k) != v}
        if differences or len(values) < minimum:
            raise AssertionError(f"{label}: {len(values)} fields, differences {differences}")
        print("CHECKED", label, len(values))

    # Parse the implicit C++ enumeration, including the first explicit ordinal.
    body = read(cpp / "Core/Protocol.hpp").split("enum class Kind :", 1)[1].split("{", 1)[1].split("};", 1)[0]
    names = re.sub(r"/\*.*?\*/|//[^\n]*", "", body, flags=re.S).strip().rstrip(",").split(",")
    kinds = {}
    for number, field in enumerate(names, 1):
        name, _, ordinal = field.strip().partition("=")
        if (ordinal and int(ordinal.strip(), 0) != number) or not name.strip().isidentifier():
            raise AssertionError(field)
        kinds[name.strip().lower()] = number
    if len(kinds) != len(names) or kinds["streamperfcontrol"] != 91:
        raise AssertionError("control message ordinals changed")
    dart = read(app / "lib/mobile/lan_link.dart")
    match("Dart control messages", kinds,
          fields(dart.split("class WireKind {", 1)[1].split("}", 1)[0], r"(\w+)\s*=\s*(\d+)"), 54)
    flags = fields(read(cpp / "Core/Capabilities.hpp"), r"(\w+) = 1ull << (\d+)")
    match("Dart capability bits", flags, fields(dart, r"(\w+) = 1 << (\d+)"), 18)
    verify("distinct capability bits", True, z.And(*[z.BoolVal(0 <= n < 64) for n in flags.values()],
           z.Distinct(*[z.BitVecVal(1 << n, 64) for n in flags.values()])))
    local, remote, requested = z.BitVecs("local remote requested", 64)
    verify("capability negotiation is intersection", True,
           (local & remote & requested == requested) ==
           z.And(local & requested == requested, remote & requested == requested))

    direct = read(cpp / "Media/Detail/MobileDirectState.hpp")
    value = r"\s*=\s*(0x[\da-fA-F]+|\d+)"
    match("Android desktop commands", fields(direct, r"\bMsg(\w+)" + value),
          fields(read(kotlin / "desktop/DesktopWireProtocol.kt"), r"\bMsg(\w+): Byte" + value), 11)
    match("Android UDP datagrams", fields(direct, r"\bUdpKind(\w+)" + value),
          fields(read(kotlin / "fec/UdpFecClient.kt"), r"\bKind(\w+): Byte" + value), 12)
    phone = read(cpp / "PhoneControl/Detail/PhoneWire.hpp") + read(cpp / "PhoneControl/Detail/PhoneUdp.hpp")
    daemon = fields(read(java / "PhoneDaemonMain.java"), r"\b(?:CMD|PKT)_(\w+)" + value)
    daemon["directendpoint"] = daemon.pop("directready")
    daemon["hellodaemon"] = daemon.pop("hello")
    daemon["audioframe"] = fields(read(java / "DirectTransport.java"), r"\bPKT_(\w+)" + value)["audioframe"]
    match("Android phone service", daemon,
          fields(read(kotlin / "phonehost/PhoneHostCrypto.kt"), r"\bMSG_(\w+)" + value), 24)
    udp = fields(read(java / "MediaDatagrams.java"), r"\b(CONTROL|BUNDLE)" + value)
    daemon.update(mediapath=udp["control"], videobundle=udp["bundle"], temporarydim=daemon["dim"],
                  startvirtualdisplay=daemon["startvirtual"], resizevirtualdisplay=daemon["resizevirtual"])
    match("Windows phone commands", daemon, fields(phone, r"\bMsg(\w+)" + value), 24)


def apple_project():
    app = Path(__file__).resolve().parents[3] / "Apps/CrossPlatform"
    ios = app / "ios"
    project = (ios / "Runner.xcodeproj/project.pbxproj").read_text(encoding="utf-8")
    # Follow the active target -> sources phase -> build files -> source paths.
    clean = re.sub(r"/\*.*?\*/", "", project)
    items = dict(re.findall(r"^\t\t([A-F0-9]{24})\s*=\s*\{(.*?)\};$", clean, re.S | re.M))

    def field(item, name):
        return re.search(rf"\b{name}\s*=\s*([^;]+);", item).group(1).strip().strip('"')

    def children(item, name):
        return [items[key] for key in re.findall(r"[A-F0-9]{24}", field(item, name))]

    runner, = [v for v in items.values() if "isa = PBXNativeTarget;" in v and field(v, "name") == "Runner"]
    sources, = [v for v in children(runner, "buildPhases") if "isa = PBXSourcesBuildPhase;" in v]
    paths = [field(items[field(v, "fileRef")], "path") for v in children(sources, "files")]
    swift = sorted((ios / "Runner").glob("*.swift"))
    if not swift or sorted(p for p in paths if p.endswith(".swift")) != [f.name for f in swift]:
        raise AssertionError(f"Runner Swift sources: {paths}")
    info = plistlib.loads((ios / "Runner/Info.plist").read_bytes())
    if not info.get("NSMicrophoneUsageDescription", "").strip():
        raise AssertionError("missing microphone usage description")
    print("CHECKED iOS Runner Swift sources and microphone purpose", len(swift))

    dart = (app / "lib/mobile/native_bridges.dart").read_text(encoding="utf-8")
    swift = "\n".join(f.read_text(encoding="utf-8") for f in swift)
    kotlin = (app / "android/app/src/main/kotlin/org/lanremote/lanremote/MainActivity.kt").read_text(
        encoding="utf-8")
    for event in ("audio", "network", "gamepad"):
        name = f"lanremote/{event}_events"
        if not (dart.count(f"EventChannel('{name}')") == 1 and
                swift.count(f'FlutterEventChannel(name: "{name}"') == 1 and
                kotlin.count(f'EventChannel(Messenger, "{name}")') == 1):
            raise AssertionError(f"missing or ambiguous native event channel {name}")
    print("CHECKED shared audio, network and gamepad event channels")


def ipc_defaults():
    # 6bb83a4 / e0294fb. Read both constants and the address at each socket call site.
    android = Path(__file__).resolve().parents[3] / "Apps/CrossPlatform/android"
    host = (android / "app/src/main/kotlin/org/lanremote/lanremote/phonehost/PhoneHostService.kt").read_text(
        encoding="utf-8")
    daemon = (android / "phone-daemon/src/org/lanremote/phonehost/daemon/PhoneDaemonMain.java").read_text(
        encoding="utf-8")
    ipc = (android / "app/src/main/kotlin/org/lanremote/lanremote/phonehost/DaemonIpc.kt").read_text(
        encoding="utf-8")
    [listen] = re.findall(r'bind\(InetSocketAddress\("([^"]+)",\s*Port\)', ipc)
    [connect] = re.findall(r'new Socket\(InetAddress.getByName\("([^"]+)"\),\s*ipcPort\)', daemon)
    [port] = re.findall(r'\bDAEMON_IPC_PORT\s*=\s*(\d+)', host)
    [default] = re.findall(r'\bDEFAULT_IPC_PORT\s*=\s*(\d+)', daemon)
    if not (ip_address(listen) == ip_address(connect) == ip_address("127.0.0.1")
            and 0 < int(port) == int(default) < 65536 and "return DEFAULT_IPC_PORT;" in daemon
            and "daemon.Listen(DAEMON_IPC_PORT)" in host and "int ipcPort = ipcPort(args);" in daemon
            and "try (Socket socket = openIpc(ipcPort))" in daemon):
        raise AssertionError("IPC default endpoint mismatch")
    print("CHECKED phone IPC default endpoints")


def frames():
    # Serial number ordering is meaningful only within a half range.
    high, delta = z.BitVecs("highest distance", 32)
    newer = lambda a, b: z.And(a != b, z.ULT(a - b, 1 << 31))
    window = z.ULE(delta, 1000)
    old_limit = z.If(z.UGT(high, 6), high - 6, 0)
    verify("old zero clamp", z.And(high == 0, delta == 1),
           newer(high - delta, old_limit), counterexample=True)
    verify("six-slot reorder window", window, newer(high - delta, high - 6) == z.ULT(delta, 6))
    verify("future frame", z.And(z.UGT(delta, 0), z.ULT(delta, (1 << 31) - 6)),
           newer(high + delta, high - 6))
    verify("old signed frame comparison", z.And(high == 0x7fffffff, delta == 1),
           high + delta > high, counterexample=True)
    verify("Android signed serial distance", True, ((high + delta) - high > 0) == newer(high + delta, high))
    verify("Android NACK status collision", z.And(high == 0xfffffffd, delta == 1),
           high + delta != -2, counterexample=True)
    group = high & ~3
    verify("current slice group", z.ULT(delta, 4), newer(group + delta, group - 1))
    verify("previous slice group", z.ULT(delta, 4), z.Not(newer(group - 4 + delta, group - 1)))
    verify("old shifted comparison", z.And(high == 0xffffffff, delta == 1),
           newer(z.LShR(high + delta, 2), z.LShR(high, 2)), counterexample=True)
    verify("future slice group", z.ULT(delta, 4), newer(group + 4 + delta, group - 1))
    verify("serial half-range ambiguous", delta == 1 << 31,
           z.Not(z.Or(newer(high, high + delta), newer(high + delta, high))))
    old, dx = z.BitVecs("old dx", 32)
    verify("cumulative displacement", True, old + dx - old == dx)
    now, first, age = z.BitVecs("now first age", 64)
    maximum = (1 << 64) - 1
    verify("old NACK addition", z.And(first == maximum - 100, now == maximum - 1, age == 101),
           z.ULT(now, first + age), counterexample=True)
    # Unsigned subtraction equals mathematical subtraction under this guard.
    verify("NACK no borrow", z.UGE(now, first),
           z.ZeroExt(1, now - first) == z.ZeroExt(1, now) - z.ZeroExt(1, first))
    verify("NACK deadline", z.UGE(now, first),
           z.UGE(now - first, age) == z.UGE(z.ZeroExt(1, now), z.ZeroExt(1, first) + z.ZeroExt(1, age)))
    i, n, key = z.BitVecs("index count key", 8)
    flags = key | 2 | (i << 4) | ((n - 1) << 6)
    verify("slice flags", z.And(z.ULE(key, 1), z.UGE(n, 2), z.ULE(n, 4), z.ULT(i, n)),
           z.And((flags & 1) == key, (flags & 2) == 2, (z.LShR(flags, 4) & 3) == i,
                 z.LShR(flags, 6) + 1 == n))


def geometry():
    # If q=floor((65535*x+floor(s/2))/s), then q*s-65535*x is this bounded residual.
    s, residual, half = z.Ints("span error half")
    rounding = z.And(s >= 1, s <= 65535, 2 * half <= s, s < 2 * half + 2,
                     residual <= half, residual > half - s)
    verify("pixel inverse after round-to-nearest", rounding, (residual + 32767) / 65535 == 0)
    x, y = z.Ints("x y")
    verify("pixel endpoints stay in 16 bits", z.And(s >= 1, s <= 65535, x >= 0, x <= s),
           z.And(x * 65535 + s / 2 >= 0, x * 65535 + s / 2 < 65536 * s))
    verify("pixel order before division", z.And(x >= 0, y >= x, y <= s),
           x * 65535 + s / 2 <= y * 65535 + s / 2)
    verify("old fit truncation", z.And(x == 1, y == 7680),
           x * 16 / y > 0, counterexample=True)
    # In the scaled branch the unrounded numerator is at most viewport * denominator.
    size, scaled = z.Ints("viewport truncated")
    fit = z.If(scaled < 1, 1, scaled)
    verify("visible centered fit", z.And(size > 0, scaled >= 0, scaled <= size),
           z.And(fit > 0, (size - fit) / 2 >= 0, (size - fit) / 2 + fit <= size))


def indexes():
    # One changed row in a duplicate-key bucket. Membership must match a fresh scan.
    row, write, length, value, new = z.Ints("row write length value new")
    keys = z.Array("keys", z.IntSort(), z.IntSort())
    domain = z.And(length > 0, row >= 0, row < length, write >= 0, write < length)
    unchanged = keys[write] == new
    updated = z.If(unchanged, keys[row] == value,
                   z.Or(z.And(row != write, keys[row] == value), z.And(row == write, new == value)))
    verify("replace duplicate-key membership", domain, updated == (z.Store(keys, write, new)[row] == value))
    # The ring in DirectTransport.java evicts its oldest audio block when full.
    read, offset = z.BitVecs("read offset", 32)
    slot = (read + offset) & 3
    verify("audio retained order", z.And(z.ULT(read, 4), z.ULT(offset, 3)),
           z.And(((read + 1 + offset) & 3) == ((slot + 1) & 3), ((read + 1 + offset) & 3) != read))
    verify("audio tail after eviction", z.ULT(read, 4), ((read + 1 + 3) & 3) == read)
    rate, floor = z.Ints("rate floor")
    reduced = z.If(rate * 4 / 5 < floor, floor, rate * 4 / 5)
    verify("stall rate floor", z.And(rate >= floor, floor >= 1, rate <= 60000000),
           z.And(reduced >= floor, reduced <= rate, rate * 4 < 2**31))


def buffers():
    h, t, mask = z.BitVecs("head tail mask", 64)
    valid = z.And(mask != 0, mask != -1, mask & (mask + 1) == 0, z.ULE(h, mask), z.ULE(t, mask))
    used = (h - t) & mask
    verify("SPSC empty", valid, (used == 0) == (h == t))
    verify("SPSC full", valid, (used == mask) == (((h + 1) & mask) == t))
    verify("SPSC push", z.And(valid, used != mask), ((((h + 1) & mask) - t) & mask) == used + 1)
    verify("SPSC pop", z.And(valid, used != 0), ((h - ((t + 1) & mask)) & mask) == used - 1)
    p, d, m = z.Ints("payload data parity")
    dims = z.And(p >= 1, p <= 0xffffff, d >= 1, d <= 64, m >= 1, m <= 32)
    verify("shard index fits one byte", dims, d + m <= 256)
    # Enumerate the divisor, so every obligation stays linear.
    verify("shard padding and coverage", dims, z.And(*[
        z.Implies(d == k, z.And(k * (1 + (p - 1) / k) >= p,
                                k * (1 + (p - 1) / k) < p + k)) for k in range(1, 65)]))
    a, b = z.Ints("parityIndex dataIndex")
    verify("Cauchy points distinct", z.And(dims, d <= a, a < d + m, b >= 0, b < d),
           z.And(a != b, a < 256))
    size, prefix, chunk = z.Ints("size prefix chunk")
    verify("decoder incomplete suffix", z.And(size >= 0, size <= 49152, prefix >= 0,
           prefix < 8 + size, chunk >= 0, chunk <= 4 * 49152), prefix + chunk <= 245767)


def pointer_motion():
    # RelativeMove clips every step. RawRelativeMove has no screen boundary here.
    p, size, dx, step = z.Ints("p extent dx step")
    clip = lambda v: z.If(v < 0, 0, z.If(v > size, size, v))
    domain = z.And(0 <= p, p <= size, size <= 65535, -4096 <= dx, dx <= 4096,
                   -4096 <= step, step <= 4096, -4096 <= dx + step, dx + step <= 4096)
    equal = clip(clip(p + dx) + step) == clip(p + dx + step)
    same = z.Or(z.And(dx >= 0, step >= 0), z.And(dx <= 0, step <= 0))
    verify("monotone relative move clipping", z.And(domain, same), equal)
    verify("reversing relative move at edge", z.And(domain, p == size, size > 2,
           dx == 2, step == -1), equal, counterexample=True)
    a, b, c, d = z.BitVecs("oldX oldY newX newY", 16)
    field = lambda v: z.Extract(15, 12, v)
    high_matches = lambda u, v: ((z.LShR(u, 8) ^ z.LShR(v, 8)) & 0xf0) == 0
    verify("packed phase and slot equality", True,
           z.And(high_matches(a, c), high_matches(b, d)) == z.And(field(a) == field(c), field(b) == field(d)))
    verify("same phase can target another contact",
           z.And(field(a) == 2, field(c) == 2, z.ULT(field(b), 10), z.ULT(field(d), 10)),
           field(b) == field(d), counterexample=True)
    scheduled, pending, move, cancel = z.Bools("scheduled pending move cancel")
    # A repaint clears both flags. Cancellation wins even if a last position is sent immediately.
    repaint = z.Not(z.Or(move, cancel))
    later = z.If(cancel, False, z.If(repaint, False, z.Or(move, scheduled)))
    dirty = z.If(cancel, False, z.If(repaint, False, z.Or(pending, z.And(move, scheduled))))
    verify("pending move owns a callback", z.Implies(pending, scheduled),
           z.And(z.Implies(dirty, later), z.Implies(cancel, z.Not(z.Or(dirty, later)))))


def window_pointer():
    # Check the stable states after a move, synchronous click flush, message, focus loss or ignored input.
    pending, posted, due, success, current, next_move = z.Bools("pending posted due success current next")
    event = z.Int("event")
    move, flush, message, release, ignored = (event == i for i in range(5))
    valid = z.And(0 <= event, event < 5, z.Implies(pending, posted))
    post = z.And(move, z.Not(due), z.Not(posted))
    sent = z.And(move, z.Or(due, z.And(post, z.Not(success))))
    consumes = z.And(message, current, posted)
    remaining = z.And(z.Or(move, pending), z.Not(z.Or(sent, flush, consumes, release)))
    wake = z.And(z.Or(posted, z.And(post, success)), z.Not(z.Or(consumes, release)))
    verify("window move has a scheduled flush", valid, z.Implies(remaining, wake))
    verify("window stale notice cannot consume a new move", z.And(valid, message, z.Not(current)),
           z.And(remaining == pending, wake == posted))
    verify("window ordered flush preserves outstanding notice", z.And(valid, flush, posted),
           z.And(z.Not(remaining), wake))
    verify("window move followed by letterbox", z.And(valid, pending, ignored), z.And(remaining, wake))
    old_post = z.And(post, z.Not(next_move))
    verify("old mouse lookahead followed by letterbox",
           z.And(valid, move, z.Not(due), z.Not(posted), next_move, success),
           z.Or(sent, old_post), counterexample=True)


def phone_commands():
    count, rank, removed = z.Ints("count rank removed")
    verify("old two inserts one eviction", count == 64, count + 2 - 1 <= 64, counterexample=True)
    move, tail_move, has_move = z.Bools("move tail_move has_move")
    replace = z.And(move, tail_move)
    drop = z.And(count == 64, move, z.Not(has_move))
    evict = z.And(count == 64, z.Not(z.Or(replace, drop)))
    after = count - z.If(evict, 1, 0) + z.If(z.Or(replace, drop), 0, 1)
    verify("phone queue capacity", z.And(0 <= count, count <= 64, z.Implies(tail_move, has_move),
           z.Implies(has_move, count > 0)), z.And(after >= 0, after <= 64, z.Implies(z.And(evict, move), has_move)))
    # At overflow the prefix shifts right, the suffix stays still, then head advances.
    head = z.Int("head")
    valid = z.And(0 <= head, head < 64, 0 <= rank, rank < 64,
                  0 <= removed, removed < 64, rank != removed)
    moved = z.If(rank < removed, rank + 1, rank)
    expected = z.If(rank < removed, rank, rank - 1)
    verify("phone eviction preserves survivor slots", valid,
           z.And((head + moved) % 64 == (head + 1 + expected) % 64, 0 <= expected, expected < 63))
    verify("phone tail after eviction", valid, (head + 1 + 63) % 64 == head)
    # An empty reader checks the predicate, then atomically unlocks and parks.
    check, park, stop, signal = z.Ints("check park stop signal")
    order = z.And(check < park, stop < signal, check < stop)
    verify("old stop notification before park", order, park < signal, counterexample=True)
    verify("stop under predicate lock", z.And(order, z.Or(stop < check, park < stop)), park < signal)


def mobile_packets():
    # The byte offsets below use the same header and payload as MobileDirectState.hpp.
    base = Path(__file__).resolve().parents[3]
    text = (base / "Include/LanRemote/Media/Detail/MobileDirectState.hpp").read_text(encoding="utf-8")
    header, limit, slices = [int(re.findall(rf"\b{name} = (\d+)u;", text)[0])
                             for name in ("UdpShardHeaderSize", "UdpMaxShardPayload", "MaxUdpFrameSlices")]
    size, start, i, n = z.Ints("body start packet count")
    length = size + header
    stride = ((length + 31) / 32) * 32
    pad = (-(start + header)) % 32
    valid = z.And(size >= 1, size <= limit, start >= 0, start < 32, n >= 2, n <= 96, i >= 0, i < n)
    verify("mobile body alignment", valid,
           z.And((start + pad + header) % 32 == 0, stride % 32 == 0, length <= stride, stride < length + 32))
    verify("mobile batch allocation", valid, z.And(pad >= 0, pad <= 31, n * stride + 31 < 2**31,
           pad + i * stride + length <= n * stride + 31))
    total, part = z.Ints("slices index")
    flags = z.If(total == 1, 0, 16 * total + part)
    verify("mobile slice nibble packing", z.And(total > 0, total <= slices, part >= 0, part < total),
           z.And(flags < 256, flags % 16 == part, z.If(flags == 0, 1, flags / 16) == total))
    # Equal partition of a frame into at most 15 slices. Enumerate only small divisors.
    frame = z.Int("frame_length")
    cap = 64 * limit
    bounds = []
    for k in range(1, slices + 1):
        ends = [frame * j / k for j in range(k + 1)]
        widths = [b - a for a, b in zip(ends, ends[1:])]
        bounds.append(z.Implies((frame + cap - 1) / cap == k,
                      z.And(ends[0] == 0, ends[-1] == frame,
                            *[z.And(w >= 1, w <= cap) for w in widths])))
    verify("balanced slices cover frame", z.And(0 < frame, frame <= slices * cap), z.And(*bounds))
    # Reused storage may be longer than a new packet. Only its valid prefix is meaningful.
    old, width, offset = z.Ints("spare_width shard_width offset")
    reuse = z.And(0 < width, width <= old, offset >= width, offset < 2 * width)
    verify("hypothetical reuse with allocation stride", z.And(reuse, width == 35, old == 1320),
           offset / old == 1, counterexample=True)
    verify("reused second shard begins at payload width", reuse,
           z.And(offset - width >= 0, offset - width < width, offset - width < old))


def audio_ring():
    cap = 48000 * 4 * 65 // 1000
    used, size, head, want = z.Ints("used size head want")
    domain = z.And(0 <= used, used <= cap, size >= 0, size < 2**64, head >= 0, head < cap)
    up = lambda n: (n + 3) / 4 * 4
    trim = up(used + size - cap // 2)
    removed = z.If(used + size <= cap, 0, z.If(trim > used, used, trim))
    old = used - removed + size
    verify("old PCM oversized packet", z.And(domain, used == 0, size == cap + 4),
           old <= cap, counterexample=True)
    retained = z.If(size > cap, size - up(size - cap), old)
    verify("PCM capacity and frame alignment", domain, z.And(retained >= 0, retained <= cap,
           z.Implies(z.And(used % 4 == 0, size % 4 == 0), retained % 4 == 0)))
    verify("PCM output consists of whole samples", z.And(domain, want >= 0),
           z.And((z.If(used < want, used, want) / 4) * 4 <= want,
                 used - (z.If(used < want, used, want) / 4) * 4 >= 0))
    index = z.Int("byte_index")
    first = z.If(used < cap - head, used, cap - head)
    where = z.If(index < first, head + index, index - first)
    verify("PCM split copy equals circular indexing", z.And(domain, 0 <= index, index < used),
           z.And(0 <= where, where < cap, where == (head + index) % cap))


def terminal():
    pending, consumed, size = z.Ints("queued consumed chunk")
    batch = z.If(pending < 4096, pending, 4096)
    valid = z.And(0 <= pending, pending <= 65536, 0 <= consumed, consumed < batch,
                  0 < size, size <= pending - consumed)
    take = z.If(size < batch - consumed, size, batch - consumed)
    verify("terminal input copy makes progress", valid,
           z.And(take > 0, take <= size, consumed + take <= batch, batch + 12 <= 4108))
    verify("terminal queue conservation", valid,
           pending - consumed - take == (pending - consumed - size) + (size - take))
    pos, start, end, length = z.Ints("pos start end length")
    valid = z.And(pos >= 0, pos < end, start >= pos, length >= 0, start + length > pos)
    distance = lambda offset: z.If(offset >= end, 0, end - offset)
    verify("replay distance decreases on progress", valid, distance(start + length) < distance(pos))
    ready = z.Bool("ready")
    # Initially ready is false. At a loop boundary readiness implies an offset at the watermark.
    state = z.And(pos >= 0, end >= 0, start >= pos, length >= 0, z.Implies(ready, pos >= end))
    accepts = z.Or(ready, pos >= end)
    verify("terminal readiness invariant after one poll", state,
           z.Implies(accepts, start + length >= end))
    verify("readiness on connection before replay", z.And(state, pos == 0, end > 0),
           pos >= end, counterexample=True)


def history():
    # OutputHistory::Append copies just the last min(size, capacity) bytes at their logical positions.
    path = Path(__file__).resolve().parents[3] / "Include/LanRemote/Terminal/Detail/OutputHistory.hpp"
    text = path.read_text(encoding="utf-8")
    size, = re.findall(r"Capacity\s*=\s*(\d+) \* 1024 \* 1024;", text)
    batch, = re.findall(r"Produced_ - Start, (\d+) \* 1024\)", text)
    cap, limit = int(size) * 1024**2, int(batch) * 1024
    made, length, pos, index, offset = z.Ints("made length pos index offset")
    end = made + length
    oldest = lambda count: z.If(count > cap, count - cap, 0)
    tail = z.If(length < cap, length, cap)
    append = z.And(made >= 0, length >= 0, end < 2**64)
    # Initially the valid range is empty. Each live byte is either retained or copied this round.
    live = z.And(append, pos >= oldest(end), pos < end)
    verify("history live bytes initialized after append", live,
           z.Or(z.And(pos >= oldest(made), pos < made), z.And(pos >= end - tail, pos < end)))
    verify("history append preserves retained slots", z.And(live, pos < made,
           index >= end - tail, index < end), pos % cap != index % cap)
    start = z.If(offset < oldest(made), oldest(made), offset)
    count = z.If(made - start < limit, made - start, limit)
    read = z.And(0 <= offset, offset <= made, made < 2**64)
    verify("history reads only initialized bytes", z.And(read, 0 <= index, index < count),
           z.And(start + index >= oldest(made), start + index < made, count <= limit))
    verify("history EOF only after final batch", read, (start + count == made) == (made - start <= limit))
    at = start % cap
    first = z.If(count < cap - at, count, cap - at)
    physical = z.If(index < first, at + index, index - first)
    verify("history split copy equals circular indexing", z.And(read, 0 <= index, index < count),
           physical == (start + index) % cap)
    verify("history monotonicity without a 64-bit lifetime bound",
           z.And(0 <= made, made < 2**64, 0 < length, length <= cap), end % (2**64) >= made,
           counterexample=True)


def native_contacts():
    root = Path(__file__).resolve().parents[3]
    mobile = root / "Apps/CrossPlatform/lib/mobile"
    text = (mobile / "desktop/native_contacts.dart").read_text(encoding="utf-8")
    limit, = re.findall(r"_Used == (0x[0-9a-fA-F]+)", text)
    slots = int(limit, 16).bit_length()
    if int(limit, 16) != 1023:
        raise AssertionError("touch slot map disagrees with wire format")
    used = z.BitVec("used", slots)
    full = z.BitVecVal((1 << slots) - 1, slots)
    chosen = z.BitVecVal(0, slots)
    # Unroll the bounded scan in reverse, so the lowest free bit wins.
    for index in reversed(range(slots)):
        bit = z.BitVecVal(1 << index, slots)
        chosen = z.If((used & bit) == 0, bit, chosen)
    verify("contact slot exists iff space remains", True, (chosen == 0) == (used == full))
    verify("lowest touch slot chosen", used != full, z.And((chosen & used) == 0,
           chosen & (chosen - 1) == 0, (used & (chosen - 1)) == chosen - 1))
    verify("contact cancellation restores prior mask", used != full, ((used | chosen) & ~chosen) == used)
    phase, slot, coordinate = z.BitVecs("phase slot coordinate", 16)
    valid = z.And(z.UGE(phase, 1), z.ULE(phase, 4), z.ULT(slot, slots), z.ULT(coordinate, 4096))
    packed = lambda tag: ((tag & 15) << 12) | (coordinate & 4095)
    verify("contact position does not overwrite phase or slot", valid,
           z.And(*[z.And(z.LShR(packed(tag), 12) == tag, packed(tag) & 4095 == coordinate)
                   for tag in (phase, slot)]))
    earlier, moved, zoom = z.Bools("previous_move current_move pinch")
    right_tap = z.And(z.Not(moved), z.Not(zoom))
    old = z.And(z.Not(z.Or(earlier, moved)), z.Not(zoom))
    verify("old two-finger tap after cancellation", z.And(earlier, right_tap), old, counterexample=True)


def transfer_states():
    # Terminal states are absorbing. Only an explicit retry may re-queue a failed item.
    queued, running, paused, confirm, complete, failed, cancelled = range(7)
    state, next_state = z.Ints("state request")
    valid = z.And(state >= 0, state <= 6, next_state >= 0, next_state <= 6)
    final = z.Or(state == complete, state == cancelled)
    progress = z.And(next_state == running, z.Or(state == queued, state == running))
    change = z.And(z.Or(next_state == paused, next_state == complete, next_state == failed,
                        next_state == cancelled),
                   z.Or(next_state == cancelled, z.And(state != failed, state != confirm)))
    update = z.If(z.And(z.Not(final), z.Or(progress, change)), next_state, state)
    verify("late callbacks preserve transfer finality", z.And(valid, final), update == state)
    verify("progress cannot resume a paused transfer", z.And(valid, next_state == running,
           z.Or(state == failed, state == paused, state == confirm)), update == state)
    start, current = z.Ints("old_entry current_entry")
    resume = z.And(current == start, current != 0, z.Not(final))
    verify("late stat does not restore an evicted transfer",
           z.And(valid, start > 0, current >= 0, current != start),
           z.If(resume, start, current) == current)
    verify("old stat writeback after purge", z.And(start > 0, current == 0),
           start == current, counterexample=True)


def input_route():
    high = z.BitVec("old_cursor", 32)
    verify("old move comparison at rollover", high == 0xffffffff, z.UGT(high + 2, high),
           counterexample=True)
    mask, bit = z.BitVecs("seen_mask previous_bit", 64)
    shifted = [z.And(z.Extract(63, step, (mask << step) | 1) == z.Extract(63 - step, 0, mask),
                     z.Extract(step - 1, 0, (mask << step) | 1) == 1) for step in range(1, 64)]
    verify("all short advances preserve retained positions", True, z.And(*shifted))
    mark = z.BitVecVal(1, 64) << bit
    verify("late arrival records exactly one position", z.And(z.ULT(bit, 64), mask & mark == 0),
           z.And(((mask | mark) ^ mask) == mark, (mask | mark) & mark != 0))
    verify("a second arrival cannot add a position", z.ULT(bit, 64),
           ((mask | mark) | mark) == (mask | mark))
    # One accepted generation, serialized by InputMutex. Loss after submission is out of scope.
    prev, latest = z.BitVecs("prior_position latest_position", 32)
    last_fast, now_fast, same_display, eligible = z.Bools(
        "last_was_fast edge_is_fast same_display eligible")
    valid = prev != latest
    # An earlier fast move used to survive a newer move sent on the ordinary path.
    old = z.If(last_fast, latest, prev)
    verify("old mixed path replays stale point", z.And(valid, z.Not(last_fast), same_display), old == latest,
           counterexample=True)
    attach = z.And(eligible, same_display)
    inline = z.And(attach, now_fast)
    enqueue = z.And(attach, z.Not(now_fast), last_fast)
    ordered = z.And(attach, z.Not(now_fast), z.Not(last_fast))
    verify("coordinate has exactly one owner", valid,
           z.Sum([z.If(t, 1, 0) for t in [inline, enqueue, ordered]]) == z.If(attach, 1, 0))
    verify("no prefix across displays or after a barrier", z.Or(z.Not(eligible), z.Not(same_display)),
           z.Not(z.Or(inline, enqueue)))
    verify("fallback only adds a direct position", z.And(attach, z.Not(now_fast)), enqueue == last_fast)
    code = (Path(__file__).resolve().parents[3] /
            "Src/LanRemote/Platform/Windows/Runtime/InputPermit.cpp").read_text(encoding="utf-8")
    section = code.split("::EnqueueInput(", 1)[1].split("::DrainInput()", 1)[0]
    start = section.index("std::scoped_lock Guard(InputMutex);")
    if not start < section.index("Generation != InputGeneration.load", start) < section.index("FastRoute.Send("):
        raise AssertionError("both paths must share the generation check")
    print("CHECKED generation precedes input dispatch")


def input_retries():
    # An acknowledgement is causally after the datagram write. Model applying it under the queue lock.
    lock, write, publish, unlock, ack = z.Ints("lock write publish unlock ack")
    old = z.And(write < ack, write < lock, lock < publish, publish < unlock,
                z.Or(ack < lock, ack > unlock))
    verify("old ACK before publication", old, ack > publish, counterexample=True)
    current = z.And(lock < write, write < ack, write < publish, publish < unlock,
                    z.Or(ack < lock, ack > unlock))
    verify("ACK sees registered input", current, ack > publish)
    root = Path(__file__).resolve().parents[3]
    code = (root / "Include/LanRemote/Media/Detail/InputRetries.hpp").read_text(encoding="utf-8")
    limit, = re.findall(r"Item\.Retries == (\d+)", code)
    first, = re.findall(r"Clock::now\(\) \+ std::chrono::milliseconds\((\d+)\)", code)
    if (int(limit), int(first)) != (12, 15):
        raise AssertionError("input retry budget changed")
    # The armed wake can be earlier than the first item if an acknowledgement removed the former minimum.
    wake, head, new = z.Ints("wake head new")
    planned = z.If(new < wake, new, wake)
    verify("input earliest deadline preserved", z.And(wake <= head, wake >= 0, new >= 0),
           z.And(planned <= new, planned <= head))
    verify("fixed polling meets a 25 ms retry deadline", z.And(wake == 15, new == 25),
           ((new + wake - 1) / wake) * wake == new, counterexample=True)
    retries, now, deadline = z.Ints("retries now deadline")
    valid = z.And(retries >= 0, retries <= int(limit), now >= 0, deadline >= 0)
    due = now >= deadline
    remove = z.And(due, retries == int(limit))
    send = z.And(due, z.Not(remove))
    count = z.If(send, retries + 1, retries)
    next_time = z.If(send, now + z.If(count <= 4, 15, 25), deadline)
    verify("input retry bounded and future", valid, z.And(count <= int(limit),
           z.Implies(z.Not(remove), next_time > now), z.Implies(send, count > retries)))

    sender = (root / "Src/LanRemote/Media/FastInputSender.cpp").read_text(encoding="utf-8")
    expiry, = re.findall(r"Clock::now\(\) - LastPong_ > std::chrono::milliseconds\((\d+)\)", sender)
    if int(expiry) != 750 or sender.count("LastPong_ = Clock::now();") != 2:
        raise AssertionError("fast path freshness contract changed")
    # Use monotonically increasing microseconds. A response at t=0 is a valid response.
    pong, probe = z.Ints("last_response_us probe_us")
    threshold = int(expiry) * 1000
    old_expired = z.And(pong / 1000 > 0, probe / 1000 > pong / 1000 + int(expiry))
    verify("old first millisecond stays ready", z.And(pong > 0, pong < 1000, probe == 800000),
           old_expired, counterexample=True)
    expired = probe - pong > threshold
    verify("silent peer expires at first overdue probe", z.And(pong >= 0, probe >= pong),
           expired == (probe > pong + threshold))
    further = z.Int("new_response_us")
    verify("a new response cannot age the link", z.And(pong >= 0, pong <= further, further <= probe),
           z.Implies(z.Not(expired), probe - further <= threshold))
    period, = re.findall(r"ProbeTimer_\.expires_after\(std::chrono::milliseconds\((\d+)\)\)", sender)
    interval = int(period) * 1000
    start = z.Int("next_probe_us")
    # If four regular periods pass without a new response, some probe must have expired.
    verify("fast channel falls back under periodic probes",
           z.And(pong >= 0, pong < start, start <= pong + interval),
           z.Or(*[start + k * interval - pong > threshold for k in range(5)]))


def media_progress():
    root = Path(__file__).resolve().parents[3]
    text = (root / "Include/LanRemote/Platform/Windows/Detail/Runtime/Types.hpp").read_text(encoding="utf-8")
    (burst, interval, normal), = re.findall(r"Elapsed < (\d+)ms \? (\d+)ms : (\d+)ms", text)
    burst, interval, normal = int(burst), int(interval), int(normal)
    # Ideal timer in microseconds, excluding work inside polling and the application's stop deadline.
    arrival = z.Int("format_frame_us")
    rounded = lambda tick: ((arrival + tick - 1) / tick) * tick
    previous = rounded(normal * 1000)
    check = z.If(arrival <= burst * 1000, rounded(interval * 1000), previous)
    verify("live resize check never later on the ideal clock", arrival >= 0,
           z.And(check >= arrival, check <= previous, previous - check <= 30000))
    verify("first three polls bound early resize wait", z.And(arrival > 0, arrival <= burst * 1000),
           check - arrival < 5000)
    sent, displayed = z.Ints("frame_at_rollback visible_frame")
    verify("old size alone confirms stale frame", z.And(sent > 0, displayed == sent),
           displayed > sent, counterexample=True)
    interval, = re.findall(r"MinimumStatsInterval = std::chrono::milliseconds\((\d+)\)", text)
    timeout, = re.findall(r"Now - \*MissingRtpSince >= std::chrono::seconds\((\d+)\)", text)
    if int(timeout) != 4 or int(interval) != 250:
        raise AssertionError("media progress contract changed")
    limit = 1000 * int(timeout)
    # Induction at each sampled boundary. An open loss run starts at 'since'; otherwise its length is zero.
    prev, now, since, duration = z.Ints("prev now since duration")
    recorded = z.Bool("recorded")
    remote_frames, remote_bytes, local_frames, local_bytes, recovering = z.Bools(
        "remote_frames remote_bytes local_frames local_bytes recovering")
    missing = z.And(remote_frames, remote_bytes, z.Not(z.Or(local_frames, local_bytes, recovering)))
    valid = z.And(prev >= 0, now - prev >= int(interval),
                  z.If(recorded, z.And(0 <= since, since < prev, duration == prev - since), duration == 0))
    new_start = z.If(recorded, since, prev)
    new_duration = z.If(missing, duration + now - prev, 0)
    restart = z.And(missing, recorded, now - since >= limit)
    verify("consecutive media gap duration", valid, new_duration == z.If(missing, now - new_start, 0))
    verify("progress resets loss timer and suppresses restart", z.And(valid, z.Or(local_frames, local_bytes)),
           z.And(new_duration == 0, z.Not(restart)))
    verify("repeated active media gap triggers at four seconds", z.And(valid, recorded),
           restart == (new_duration >= limit))
    verify("one delayed sample proves sustained loss", z.And(valid, missing, z.Not(recorded)),
           (new_duration >= limit) == restart, counterexample=True)
    # The network budget is unsigned. Negotiation starts once: early iff neither stream needs caps.
    audio = z.Bool("audio")
    rate = z.BitVec("network_kbps", 32)
    early = z.And(z.Not(audio), rate == 0)
    needs_caps = z.Or(audio, z.UGT(rate, 0))
    verify("SDP waits for audio or rate feedback", True, z.Xor(early, needs_caps))
    # A held snapshot is read and the waiter enters the queue under the same mutex.
    check, park, changed, signal = z.Ints("check park changed signal")
    order = z.And(check < changed, check < park, changed < signal)
    verify("preload snapshot cannot miss the transition",
           z.And(order, z.Or(changed < check, park < changed)), park < signal)


def mobile_idle():
    # A length greater than 64 is possible, but every position before the tail is discrete.
    length, prior_moves, last_move = z.Ints("android_size prior_moves last_move")
    moves = prior_moves + last_move
    valid = z.And(length >= 1, prior_moves >= 0, prior_moves < length,
                  last_move >= 0, last_move <= 1, z.Implies(length > 64, prior_moves == 0))
    evicted = z.If(z.And(length >= 64, moves > 0), 1, 0)
    verify("Android backlog append preserves discrete prefix", valid,
           z.Implies(length + 1 - evicted > 64, moves == evicted))
    verify("Android backlog pop preserves discrete prefix", valid,
           z.Implies(length - 1 > 64, prior_moves == 0))
    verify("Android long queue eviction only needs the tail", z.And(valid, length > 64),
           (moves > 0) == (last_move == 1))
    verify("Android discrete queue is not bounded by 64", z.And(valid, length == 64, moves == 0),
           length + 1 - evicted <= 64, counterexample=True)
    revision, earlier, later = z.Ints("displayed earlier later")
    choose = lambda a, b: z.If(b > a, b, a)
    ordered = z.And(revision >= 0, earlier > 0, later > earlier)
    verify("phone host ignores reordered responses", ordered,
           choose(choose(revision, earlier), later) == choose(choose(revision, later), earlier))
    verify("old delayed status update", z.And(ordered, revision < earlier),
           earlier == choose(revision, later), counterexample=True)
    # A Dart isolate cannot interleave work between the last synchronous check and assigning _Idle.
    queued, sleeping, stopped, timer = z.Bools("queued sleeping stopped timer")
    event = z.Int("event")
    enqueue, beat, stop, park = (event == i for i in range(4))
    allowed = z.And(z.Implies(sleeping, z.And(z.Not(queued), timer, z.Not(stopped))),
                    event >= 0, event < 4, z.Implies(park, z.And(timer, z.Not(queued), z.Not(stopped))))
    waiting = z.Or(park, z.And(sleeping, z.Not(z.Or(enqueue, beat, stop))))
    verify("desktop command wakes a parked reader", z.And(allowed, sleeping, enqueue), z.Not(waiting))
    verify("desktop idle state has a timer and no pending command", allowed,
           z.Implies(waiting, z.And(timer, z.Not(beat), z.Not(z.Or(queued, enqueue, stopped, stop)))))
    before, arrival, next_ping = z.Ints("before arrival next_ping")
    verify("uninterruptible heartbeat guarantees prompt dispatch",
           z.And(before >= 0, arrival > before, next_ping == before + 550, arrival < next_ping),
           next_ping - arrival <= 16, counterexample=True)


def middleware():
    hub = (Path(__file__).resolve().parents[3] / "Services/Hub/Hub.cpp").read_text(encoding="utf-8")
    stages = [hub.index(item) for item in ("auto PeerId = DeviceId(", "co_await ReadFrame(Tls)",
                                          "if (Phase != Command)", "Id = std::move(PeerId);",
                                          "co_await CommandV1(Request)")]
    if stages != sorted(stages):
        raise AssertionError("first command publication order changed")
    # One event loop. First-frame reception may yield, assigning the completed identity does not.
    opened, read, publish, refresh = z.Ints("opened first_frame publication refresh")
    before = z.And(opened >= 0, opened < read, opened <= refresh, refresh < read)
    verify("old hub exposes unfinished command", z.And(before, publish == opened),
           refresh < publish, counterexample=True)
    verify("awaiting first frame has no published session", z.And(before, publish >= read),
           refresh < publish)
    first, second, removed, count = z.Ints("first second removed count")
    order = z.And(0 <= first, first < second, second < count, removed >= 0, removed < count,
                  removed != first, removed != second)
    rank = lambda i: z.If(i < removed, i, i - 1)
    verify("Hub cancellation preserves FIFO", order, z.And(0 <= rank(first), rank(first) < rank(second),
           rank(second) < count - 1))
    verify("Hub head after cancellation", z.And(count >= 2, removed >= 0, removed < count,
           0 <= first, first < count, removed != first), (rank(first) == 0) == (first == z.If(removed == 0, 1, 0)))
    # A successful write checks the port then sends in one shared interval.
    begin, check, send, end, remove, reuse = z.Ints("begin lookup send end remove reuse")
    write = z.And(begin < check, check < send, send < end, remove < reuse)
    exclusive = z.And(z.Or(remove < begin, end < remove), z.Or(reuse < begin, end < reuse))
    stale = z.And(check < remove, reuse < send)
    verify("TURN lifetime within shared lock", z.And(write, exclusive), z.Not(stale))
    verify("TURN early unlock admits reuse", write, z.Not(stale), counterexample=True)


if __name__ == "__main__":
    workspace()
    file_picker()
    wire_contracts()
    apple_project()
    ipc_defaults()
    frames()
    geometry()
    indexes()
    buffers()
    pointer_motion()
    window_pointer()
    phone_commands()
    mobile_packets()
    audio_ring()
    terminal()
    history()
    native_contacts()
    transfer_states()
    input_route()
    input_retries()
    media_progress()
    SessionInvariants.first_snapshot(verify)
    SessionInvariants.frame_publication(verify)
    SessionInvariants.video_clock(verify)
    SessionInvariants.direct_video(verify)
    SessionInvariants.late_video(verify)
    SessionInvariants.reassembly(verify)
    SessionInvariants.decode_queue(verify)
    SessionInvariants.startup(verify)
    SessionInvariants.capture(verify)
    SessionInvariants.caption(verify)
    SessionInvariants.device_rows(verify)
    InteractionInvariants.run(verify)
    mobile_idle()
    middleware()
