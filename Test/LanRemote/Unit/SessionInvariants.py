"""Session publication and live video timing. Called from Invariants.py."""
from pathlib import Path
import re

import z3 as z


def ordered(source, *stages):
    cursor = 0
    for stage in stages:
        cursor = source.index(stage, cursor) + len(stage)


def first_snapshot(verify):
    # A newly created active session with ClipboardSync initially disabled.
    # The strand finishes Update before invoking the first synchronous observer.
    root = Path(__file__).resolve().parents[3]
    runtime = root / "Src/LanRemote/Platform/Windows/Runtime"
    service = (runtime / "Service.cpp").read_text(encoding="utf-8")
    viewer = (runtime / "ViewerHandshake.cpp").read_text(encoding="utf-8")
    public = (root / "Include/LanRemote/Platform/Windows/Runtime.hpp").read_text(encoding="utf-8")
    publish = "SetPhase(Current, Phase::Streaming);"
    if viewer.count(publish) != 1 or "bool ClipboardSync = false;" not in public:
        raise AssertionError("recheck initial state and publication sites")
    ordered(viewer, "Current->Info.ClipboardSupported = AcceptedInfo.Clipboard;",
            "if (!Current->Stopped && AcceptedInfo.Clipboard && Options.DefaultClipboardShare)",
            "Current->Info.ClipboardSync = true;", "Current->LastClipboardSeq = ClipboardSequence();",
            "Current->NextDisplayCommand = DisplayCommand{};", publish, "RunViewerTelemetry(")
    ordered(service, "DesktopService::State::SetPhase(", "if (Current->Stopped)",
            "Current->Info.Phase = Next;", "Update();")
    ordered(service, "DesktopService::State::Update()", "Latest.Session = Active->Info;",
            "std::scoped_lock Guard(ViewMutex);", "View = std::move(Latest);", "Options.StateChanged();")
    print("CHECKED first snapshot initialization and synchronous publication sites")

    negotiated, enabled = z.Bools("negotiated enabled")
    prepare, stage, copy, commit, notify = z.Ints("prepare stage snapshot commit notify")
    completed = z.And(stage >= 0, prepare >= 0, stage < copy, copy < commit, commit < notify)
    want = z.And(negotiated, enabled)
    observed = z.And(want, prepare < copy)
    verify("old first streaming snapshot could omit opt-in", z.And(completed, notify < prepare),
           observed == want, counterexample=True)
    verify("first streaming snapshot reflects both local opt-in and negotiation",
           z.And(completed, prepare < stage), observed == want)
    # Peer permission is independent of the local opt-in, including after reconnect.
    allowed = z.Bool("peer_allowed")
    verify("local synchronization alone cannot establish peer permission",
           z.And(completed, prepare < stage, observed), allowed, counterexample=True)


def frame_publication(verify):
    root = Path(__file__).resolve().parents[3]
    progress = (root / "Include/LanRemote/Media/Detail/FrameProgress.hpp").read_text(encoding="utf-8")
    ordered(progress, "Sizes_[Next & 1].store(Size, std::memory_order_release);",
            "Count_.store(Next, std::memory_order_release);",
            "const auto Count = Count_.load(std::memory_order_acquire);",
            "Sizes_[Count & 1].load(std::memory_order_acquire);",
            "if (Count == Count_.load(std::memory_order_acquire))")
    endpoint = (root / "Src/LanRemote/Media/Endpoint.cpp").read_text(encoding="utf-8")
    ordered(endpoint, "Self.Frames.Publish(Self.PendingFrameSize);", "Self.RecordActiveFrameTime(true);")
    print("CHECKED alternating release stores, acquire reread and notification order")
    # One serialized writer, coherent atomic locations, fewer than 2^64 publications in the session.
    # Read of count c acquires size c. Read of size n acquires publication n-1 or later.
    first, size, last = z.Ints("first_counter size_generation second_counter")
    loads = z.And(0 <= first, first <= size, size < 2**64, first <= last, last < 2**64,
                  last >= size - 1)
    stable = z.And(loads, last == first)
    verify("one slot can mix an old count and an unpublished size", stable,
           first == size, counterexample=True)
    verify("two slots alone cannot protect a reader spanning two publications",
           z.And(loads, first % 2 == size % 2, size > first),
           first == size, counterexample=True)
    verify("equal surrounding counters and alternating slots select one frame",
           z.And(stable, first % 2 == size % 2), first == size)
    verify("observing a later write to the same slot forces a retry",
           z.And(loads, first % 2 == size % 2, first < size), last > first)
    # Multiple independent writers would violate the single-pad assumption.
    left, right = z.Ints("left_publisher right_publisher")
    verify("two publishers can claim the same slot without serialization",
           z.And(first >= 0, left == first + 1, right == first + 1),
           left % 2 != right % 2, counterexample=True)


def video_clock(verify):
    # Compare one additional deadline wait, holding downstream processing fixed.
    # No claim about GPU, queues, transport, wall-clock scheduling or display delay.
    ready, deadline, overhead = z.Reals("ready deadline downstream")
    period, capture = z.Reals("period capture")
    domain = z.And(period > 0, 0 <= capture, capture <= period, ready >= capture,
                   0 <= deadline, deadline <= capture + period, overhead >= 0)
    original = z.If(ready < deadline, deadline, ready) + overhead
    paced = ready + overhead
    verify("removing a single bounded frame wait saves at most one period", domain,
           z.And(paced <= original, original - paced <= period))
    verify("removing that wait need not speed up a late frame", z.And(domain, ready >= deadline),
           paced < original, counterexample=True)
    verify("half-period capture floor limits single-wait speedup to three",
           z.And(domain, 2 * capture >= period), original <= 3 * paced)
    verify("no unconditional thousandfold gain from removing one wait",
           z.And(domain, 2 * capture >= period, deadline > ready),
           original >= 1000 * paced, counterexample=True)


def direct_video(verify):
    # 32-bit stream order, with no valid distance reaching half the ring.
    previous, frame = z.BitVecs("accepted_frame offered_frame", 32)
    active, key, pushed = z.Bools("chain_active keyframe sink_accepted")
    queued = z.Int("queued")
    distance = frame - previous
    later = z.And(distance != 0, z.ULT(distance, 2**31))
    offer = z.And(later, z.Or(key, z.And(active, distance == 1, queued < 4)))
    accepted = z.And(offer, pushed)
    after = z.If(accepted, frame, previous)
    valid = z.If(later, accepted, active)
    context = queued >= 0
    verify("delta submission has an accepted predecessor", z.And(context, offer, z.Not(key)),
           z.And(active, frame == previous + 1, queued < 4))
    verify("failed appsrc submission preserves last id and stops prediction",
           z.And(context, offer, z.Not(pushed)), z.And(after == previous, z.Not(valid)))
    verify("old unconditional frame advance can accept a dependent delta after a failure",
           z.And(context, active, queued < 4, distance == 1, z.Not(key), z.Not(pushed)),
           frame + 1 == after + 1, counterexample=True)
    verify("stale media does not disturb an active chain", z.And(context, active, z.Not(later)),
           z.And(valid, after == previous))
    verify("old keyframe discontinuity branch was unreachable",
           z.And(context, later), z.Not(z.And(key, z.And(z.Not(key), distance != 1))))
    reset = z.And(offer, z.Or(z.Not(active), distance != 1))
    verify("only a keyframe may resume after a gap", z.And(context, reset), key)
    verify("first frame after wrap is contiguous", z.And(previous == 2**32 - 1, frame == 0),
           z.And(later, distance == 1))
    # No empty bodies. Offsets in the final buffer count only decoded chunk bytes.
    index, total, offset, size = z.Ints("chunk count body_offset packet_size")
    prefix = z.And(1 <= total, total <= 255, index >= 0, index < total,
                   0 <= offset, offset <= index * 32000, 8 < size, size <= 32008)
    end = offset + size - 8
    verify("native 32k chunks compose without header gaps or 32-bit overflow", prefix,
           z.And(offset < end, end <= (index + 1) * 32000, end <= 8160000, end < 2**31))


def late_video(verify):
    root = Path(__file__).resolve().parents[3] / "Src/LanRemote/Media"
    encoder = (root / "EncoderControl.cpp").read_text(encoding="utf-8")
    surface = (root / "DxgiSurface.cpp").read_text(encoding="utf-8")
    ordered(encoder, 'HasProperty(Encoder, "repeat-sequence-header")',
            "Config.Video.Codec != VideoCodec::H264 ||", "Plan.Nvenc && Config.DirectLanKey.has_value()",
            'g_object_set(Encoder, "repeat-sequence-header", Repeat ? TRUE : FALSE')
    ordered(surface, "GST_D3D11_MEMORY_TRANSFER_NEED_UPLOAD", "gst_memory_map(Mem, &Upload",
            "GST_MAP_READ | GST_MAP_D3D11", "return false;", "gst_memory_unmap(Mem, &Upload);",
            "D3d11DeviceLock DevLock", "gst_d3d11_memory_get_resource_handle(D3dMem)")
    print("CHECKED direct sequence header setting and D3D upload order")

    # This concerns parameter availability, not whether a particular decoder will accept the stream.
    h264, nvenc, direct, initial, key = z.Bools("h264 nvenc direct initial_idr_received idr_received")
    previous = z.Not(h264)
    repeat = z.Or(previous, z.And(nvenc, direct))
    branch = z.And(h264, nvenc, direct)
    verify("only direct NVENC H264 changes repeated header policy", z.Not(branch), repeat == previous)
    verify("a lost first IDR formerly left late receivers without parameter sets",
           z.And(branch, key), z.Or(initial, z.And(key, previous)), counterexample=True)
    verify("direct NVENC IDR carries parameter sets even after initial loss",
           z.And(branch, key, z.Not(initial)), z.Or(initial, z.And(key, repeat)))
    verify("repeated headers do not compensate for every lost IDR",
           z.And(branch, z.Not(initial)), z.And(key, repeat), counterexample=True)

    # A successful D3D11 READ map commits pending writes. The sample is owned for the entire read.
    cpu, gpu = z.Ints("staged_version committed_version")
    success = z.Bool("map_success")
    pending = gpu < cpu
    readable = z.Or(z.Not(pending), success)
    committed = z.If(z.And(pending, success), cpu, gpu)
    verify("raw D3D texture may lag the CPU producer", z.And(cpu >= gpu, gpu >= 0),
           cpu == gpu, counterexample=True)
    verify("every submitted texture is current under the map contract",
           z.And(cpu >= gpu, gpu >= 0, readable), committed == cpu)
    verify("upload failure cannot submit stale texture", z.And(gpu >= 0, pending, z.Not(success)),
           z.Not(readable))


def reassembly(verify):
    root = Path(__file__).resolve().parents[3]
    source = (root / "Src/LanRemote/Core/DirectTransport.cpp").read_text(encoding="utf-8")
    ordered(source, "Target->ReceivedData = 0;", "if (Slot.Present[Header->ShardIndex])",
            "Slot.Parity.resize(", "Slot.Present[Header->ShardIndex] = true;",
            "Slot.ReceivedData += Header->ShardIndex < Slot.DataShards;", "++Slot.ReceivedCount;",
            "Slot.ReceivedCount < Slot.DataShards", "Slot.ReceivedData < Slot.DataShards",
            "Slot.FrameBytes > MaxBytes", "Output.Payload.swap(Slot.Slab)")
    print("CHECKED parity reservation, duplicate filter and delivery order")
    # One slot, fixed validated header, independent data and parity bitmaps initially empty.
    k, m, data, parity = z.Ints("data_count parity_count received_data received_parity")
    kind, seen = z.Bools("is_data already_seen")
    valid = z.And(k > 0, k <= 64, m > 0, m <= 32, data >= 0, data <= k, parity >= 0, parity <= m)
    used = z.If(kind, data, parity)
    step = z.And(valid, z.If(seen, used > 0, used < z.If(kind, k, m)))
    next_data = data + z.If(z.And(kind, z.Not(seen)), 1, 0)
    next_parity = parity + z.If(z.And(z.Not(kind), z.Not(seen)), 1, 0)
    received = data + parity + z.If(seen, 0, 1)
    verify("data and parity populations stay bounded and sum to the total", step,
           z.And(next_data <= k, next_parity <= m, received == next_data + next_parity))
    verify("recovery always has allocated parity and sufficient distinct shards",
           z.And(step, received >= k, next_data < k),
           z.And(next_parity > 0, next_parity >= k - next_data))
    verify("counting duplicates could deliver before all data is present",
           z.And(step, seen, parity == 0, data + 1 == k), data == k, counterexample=True)
    i, width, body = z.Ints("shard_index shard_bytes body_bytes")
    # Bound includes all 24-bit payloads fragmented by Fragment(). The UDP limit is lower.
    packet = z.And(valid, 0 <= i, i < k + m, width > 0, width <= 0xffffff)
    index = z.If(i < k, i, i - k)
    capacity = z.If(i < k, k, m) * width
    verify("packed data and parity intervals stay inside their respective reservations", packet,
           z.And(index * width >= 0, (index + 1) * width <= capacity, capacity < 2**31))
    verify("a storage capacity bound alone need not put data in the last shard",
           z.And(packet, 0 < body, body <= k * width, i == k - 1),
           i * width < body, counterexample=True)
    limit = z.Int("fragment_limit")
    # k = min(ceil(body / limit), 64), width = ceil(body / k).
    generated = z.And(packet, limit > 0, 0 < body, body <= 0xffffff, i < k,
                      (k - 1) * limit < body, z.Or(k == 64, body <= k * limit),
                      (width - 1) * k < body, body <= k * width)
    verify("the 64-shard cap can create all-padding shards",
           z.And(generated, limit == 1, body == 65, i == 63),
           i * width < body, counterexample=True)
    verify("each data shard carries bytes when the original fragment limit fits",
           z.And(generated, body <= k * limit), i * width < body)
    verify("padding is always shorter than the number of data shards", generated,
           z.And(0 <= k * width - body, k * width - body < k))
    offset = z.Int("frame_byte")
    verify("a delivered byte always lies within a packed data shard",
           z.And(generated, 0 <= offset, offset < body, i * width <= offset, offset < (i + 1) * width),
           z.And(0 <= offset - i * width, offset - i * width < width, offset < k * width))


def decode_queue(verify):
    source = (Path(__file__).resolve().parents[3] / "Apps/CrossPlatform/android/app/src/main/kotlin"
              / "org/lanremote/lanremote/fec/FecDecodeQueue.kt").read_text(encoding="utf-8")
    ordered(source, "ThreadPoolExecutor(1, 1,", "ArrayBlockingQueue(4)", "Worker.queue.clear()",
            "Chain().also { Current.set(it) }", "Worker.execute", "if (!Group.Valid)",
            "Decode(Frame)", "Group.Valid = false", "Current.compareAndSet(Group, null)")
    print("CHECKED FEC queue size, serial execution and chain invalidation")

    # Linearized producer, one FIFO consumer. Transitions count waiting work only.
    n, event = z.Ints("waiting event")
    step = z.And(0 <= n, n <= 4, 0 <= event, event <= 2, z.Implies(event == 0, n > 0))
    # 0 = worker takes one, 1 = new key replaces all pending work, 2 = enqueue P.
    after = z.If(event == 0, n - 1, z.If(event == 1, 1, z.If(n < 4, n + 1, n)))
    verify("four waiting frames is inductive from zero", step, z.And(0 <= after, after <= 4))
    verify("unbounded executor can exceed decoder queue depth", z.And(step, event == 2),
           n + 1 <= 4, counterexample=True)
    # Chain identities are unique and a null current chain is encoded as zero.
    old, active = z.Ints("old_chain active_chain")
    failed = z.And(old > 0, active >= 0)
    result = z.If(active == old, 0, active)
    verify("late failure preserves a newer chain", z.And(failed, active > old), result == active)
    verify("current failure closes its chain", z.And(failed, active == old), result == 0)
    verify("shared failure flag can reclose a newer chain", z.And(failed, active > old),
           z.IntVal(0) == active, counterexample=True)
    valid, ok = z.Bools("valid decoded")
    next_valid = z.And(valid, ok)
    verify("failed FIFO group stays closed across arbitrary later results", z.Not(valid), z.Not(next_valid))


def startup(verify):
    root = Path(__file__).resolve().parents[3]
    linux = (root / "Src/LanRemote/Controller/Viewer.cpp").read_text(encoding="utf-8")
    ordered(linux, "const auto Remaining = *RecoverUntil - Clock::now();",
            "if (Remaining <= Clock::duration::zero())", "ceil<ControlChannel::Duration>(Remaining)",
            "Elapsed < 100ms ? 2ms : 20ms")
    left, delay, requested = z.Ints("remaining_us preemption_us requested_ms")
    live = z.And(left > 0, requested > 0)
    verify("second clock read can produce a nonpositive recovery budget",
           z.And(live, delay >= 0), (left - delay + 999) / 1000 > 0, counterexample=True)
    rounded = (left + 999) / 1000
    budget = z.If(rounded < requested, rounded, requested)
    verify("single-clock timeout is positive and respects the requested upper bound", live,
           z.And(budget > 0, budget <= requested, 1000 * budget < left + 1000))
    t = z.Int("elapsed_us")
    old = (t + 19999) / 20000 * 20000
    new = z.If(t <= 100000, (t + 1999) / 2000 * 2000, old)
    verify("startup polling has no later ideal check and identical slow path", t >= 0,
           z.And(new >= t, new <= old, old - new <= 18000,
                 z.If(t <= 100000, new - t < 2000, new == old)))

    folder = root / "Apps/CrossPlatform/lib/mobile/desktop"
    page = (folder / "desktop_page.dart").read_text(encoding="utf-8")
    session = (folder / "desktop_web_session.dart").read_text(encoding="utf-8")
    ordered(page, "late final WebViewController _Web = WebViewController();", "void initState()")
    ordered(session, "_ViewportReady = _RestoreViewport();", "if (_PreferNativeDirect)",
            "await _StartAfterViewport();", "await _EnsureWebViewLoaded();",
            "await _ViewportReady;", "if (!mounted || _Exiting || _Loaded) return;",
            "_Loaded = true;", "unawaited(_Connect());")
    print("CHECKED Linux scheduling and mobile viewport readiness sites")
    web, store, closed = z.Ints("web_ready preferences_ready closed")
    initial = z.And(web >= 0, store >= 0)
    joined = z.If(web < store, store, web)
    verify("independent startup work overlaps by the shorter duration", initial,
           z.And(joined >= web, joined >= store, web + store - joined == z.If(web < store, web, store)))
    verify("ready event alone can connect before preferences", initial, web >= store, counterexample=True)
    verify("exiting during either prerequisite prevents connection",
           z.And(initial, 0 <= closed, z.Or(closed <= web, closed <= store)), joined >= closed)


def capture(verify):
    directory = Path(__file__).resolve().parents[3] / "Src/LanRemote/Media"
    source = (directory / "DxgiDuplicator.cpp").read_text(encoding="utf-8")
    ordered(source, "const auto Due = detail::CaptureDue(Next, GatePeriod);",
            "PacerWake.wait_until(Guard, Stop, Due", "DxgiDupl->AcquireNextFrame(",
            "!detail::WriteTexture(", "Next = detail::AfterCapture(", "ToPush = FinishCapture(")
    helper = (directory.parents[2] / "Include/LanRemote/Media/Detail/D3d11Memory.hpp").read_text(encoding="utf-8")
    ordered(helper, "gst_memory_map(Memory, &Map,", "D3d11DeviceLock Guard(Native->device);",
            "Populate(reinterpret_cast", "gst_memory_unmap(Memory, &Map);", "return true;")
    if "Next > GateNow" in source:
        raise AssertionError("a frame-rate check can discard the last acquired change")
    print("CHECKED DXGI waits before acquisition and advances after the buffer copy")

    source = (directory / "HdrCapture.cpp").read_text(encoding="utf-8")
    ordered(source, "OldPool = std::move(Pool);", "ClearPendingWgc();",
            "OldPool->remove_FrameArrived(Token);", "detail::CloseRuntimeObject(OldPool);")
    ordered(source, "Frames != Pool.Get()", "ClearPendingWgc();", "PendingWgc = std::move(Frame);",
            "Clock::now() < WgcDeadline()", "PacerWake.notify_all();", "TakeWgcFrameLocked();")
    ordered(source, "if (PendingWgc)", "PacerWake.wait_until(Lock, Stop, Due,",
            "Output = TakeWgcFrameLocked();", "PushBufferSerialized(Output, std::move(Lock));")
    print("CHECKED WGC replacement, wakeup and old-pool retirement")

    # One retained update followed by a static source. No capture or mapping errors.
    period, arrival = z.Ints("period_ns final_change_ns")
    domain = z.And(period > 4, 0 < arrival, arrival < period)
    due = period - period / 4
    acquire = z.If(arrival < due, due, arrival)
    verify("post-acquisition limit can swallow the last update", domain,
           arrival + period / 4 >= period, counterexample=True)
    verify("a retained final change reaches the next eligible acquisition", domain,
           z.And(acquire >= arrival, acquire >= due, acquire <= period, acquire - arrival < period))
    verify("integer quarter-period boundary unchanged", domain,
           (arrival < due) == (period > arrival + period / 4))
    wgc = period - period / 3
    verify("previous WGC callback can drop the sole last change", domain,
           arrival + period / 3 >= period, counterexample=True)
    verify("WGC keeps the original eligibility boundary", domain,
           (arrival < wgc) == (period > arrival + period / 3))
    # Single slot under the capture lock. Successful conversion, no stop, a timely timer.
    newer = z.Int("replacement_ns")
    submit = z.If(newer < wgc, wgc, newer)
    verify("latest early WGC frame can be emitted without another arrival",
           z.And(domain, arrival < newer, newer < wgc),
           z.And(submit >= newer, submit == wgc, submit - newer < period))
    pending, held = z.Bools("pending_frame incoming_frame")
    replaced = z.If(z.And(pending, held), 1, 0)
    after = z.If(z.Or(pending, held), 1, 0)
    verify("one-slot replacement closes exactly the superseded frame", z.BoolVal(True),
           z.If(pending, 1, 0) + z.If(held, 1, 0) == replaced + after)
    timer_lag = z.Int("scheduler_lag_ns")
    verify("the deadline does not bound wall-clock delivery under arbitrary scheduling",
           z.And(domain, arrival < wgc, timer_lag >= 0), wgc + timer_lag <= period, counterexample=True)
    now, target = z.Ints("grab_ns target_ns")
    normal = z.And(period > 4, target > 0, now >= target - period / 4)
    following = z.If(target < now - period, now, target) + period
    verify("next normal acquisition deadline stays within one period", normal,
           z.And(following >= now, following - period / 4 <= now + period))
    verify("always advancing on an early forced frame delays the next ordinary change",
           z.And(domain, arrival < due), period * 2 - period / 4 <= period, counterexample=True)


def caption(verify):
    path = Path(__file__).resolve().parents[3] / "Include/LanRemote/Platform/Windows/Detail/Desktop"
    ids = (path / "SessionIds.hpp").read_text(encoding="utf-8")
    fields = dict(re.findall(r"constexpr (?:int|unsigned) (\w+) = (\d+);", ids))
    values = [int(fields["Caption" + suffix + "Id"]) for suffix in ("Min", "Max", "Close")]
    if values != list(range(values[0], values[0] + 3)) or not re.search(
            r"CaptionHits\{HTMINBUTTON, HTMAXBUTTON, HTCLOSE\}", ids):
        raise AssertionError("caption button dispatch is not in drawing order")
    print("CHECKED minimize, maximize and close ids and caption hit order")
    dpi, width = z.Ints("dpi width_px")
    px = lambda dip: (dip * dpi + 48) / 96
    button, pad, menu = [px(int(fields[key])) for key in ("CaptionButtonWidth", "CaptionInset", "MenuWidth")]
    # A 500 DIP integrated window or wider. Extra width is expressed in physical pixels.
    row = z.And(dpi >= 96, dpi <= 384, width >= px(500))
    left = width - button * 3
    verify("500 DIP integrated title leaves room for controls and status", row,
           z.And(left - menu - pad >= 2 * pad + px(118), button > px(2) + 1))
    for i in range(3):
        center = left + i * button + button / 2
        verify(f"caption center {i} maps to its own hit target", row,
               z.And(left + i * button <= center, center < left + (i + 1) * button,
                     center < width - px(2), (center - left) / button == i))

    alpha, source, product = z.Ints("alpha source_channel dest_times_inverse_alpha")
    # All color channels are in [0,255]. Premultiplication keeps the source term <= alpha.
    rgba = z.And(0 <= alpha, alpha <= 255, 0 <= source, source <= alpha,
                 0 <= product, product <= 255 * (255 - alpha))
    expected = (product + 127) / 255
    biased = product + 128
    verify("packed alpha halves have no cross-channel carry", rgba,
           z.And(biased + biased / 256 < 65536, source + expected <= 255))
    verify("paired integer channels round identically to division by 255", rgba,
           (biased + biased / 256) / 256 == expected)
    verify("unsigned high-half multiply implements rounded division by 255", rgba,
           (biased * 257) / 65536 == expected)
    verify("a fully opaque background stays opaque after blending",
           z.And(rgba, source == alpha, product == 255 * (255 - alpha)), source + expected == 255)
    pixel = z.BitVec("gdi_pixel", 32)
    opaque = pixel | 0xff000000
    verify("restoring caption opacity leaves all RGB bits unchanged", z.BoolVal(True),
           z.And(z.Extract(31, 24, opaque) == 255, z.Extract(23, 0, pixel) == z.Extract(23, 0, opaque)))


def device_rows(verify):
    # n is an end sentinel, strictly greater than each live, pre-sort row index.
    n, key, addr, earlier = z.Ints("rows first_id first_address candidate")
    valid = z.And(n > 0, 0 <= key, key <= n, 0 <= addr, addr <= n)
    first = z.If(key < addr, key, addr)
    verify("no match in either device index exactly means append", valid,
           (first == n) == z.And(key == n, addr == n))
    verify("first row satisfying either criterion is the smaller of the first matches",
           z.And(valid, 0 <= earlier, earlier < n, z.Or(earlier >= key, earlier >= addr)),
           z.And(z.Or(first == key, first == addr), first <= earlier))
    verify("always preferring an ID can select a later row than the scan",
           z.And(valid, key < n, addr < n), first == key, counterexample=True)
    # An account row only ever follows a paired row or another row with the same ID.
    location, previous, advertised = z.Ints("row_address old_address advertised_address")
    found = z.Bool("has_id_broadcast")
    initial = z.If(found, advertised, previous)
    verify("account merge cannot change the cached primary address",
           location == initial, z.If(found, advertised, location) == location)
    seen = z.Array("listed", z.IntSort(), z.BoolSort())
    offered, other = z.Ints("offered_address next_address")
    updated = z.Store(seen, offered, True)
    verify("Linux second occurrence cannot append the same address",
           other == offered, z.Select(updated, other))
    verify("Linux insertion preserves prior membership of every other address",
           other != offered, z.Select(updated, other) == z.Select(seen, other))

    root = Path(__file__).resolve().parents[3] / "Apps/CrossPlatform/windows/runner/Workspace"
    header = (root / "BridgeState.hpp").read_text(encoding="utf-8")
    control = header[header.index("inline auto VisibleControls"):header.index("using Controls =")]
    for name in ("Session.File.Id", "Session.ClipboardAllowed", "Session.InputBlocked", "Current.Confirmation->Id"):
        if name not in control:
            raise AssertionError(f"immediate update trigger missing {name}")
    print("CHECKED control state identity and immediate visibility changes")
    pending, next_pending, old_id, next_id, age = z.Ints("has_confirmation has_next old_id next_id age_ms")
    same = pending == next_pending
    replaced = z.And(pending == 1, next_pending == 1, old_id != next_id, 0 <= age, age < 350)
    verify("presence alone can throttle a replacement confirmation", replaced,
           z.Not(z.And(same, age < 350)), counterexample=True)
    verify("replacement confirmation cannot be hidden by the telemetry gate", replaced,
           z.Not(z.And(same, old_id == next_id, age < 350)))
