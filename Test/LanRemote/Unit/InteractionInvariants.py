"""Invariants spanning session startup, UI delivery and device lifetimes."""
from pathlib import Path

import z3 as z

from SessionInvariants import ordered


ROOT = Path(__file__).resolve().parents[3]
MOBILE = ROOT / "Apps/CrossPlatform/lib/mobile"


def receiver(verify):
    """Linearize publication and each move at their mutex critical sections."""
    endpoint = (ROOT / "Src/LanRemote/Media/Endpoint.cpp").read_text(encoding="utf-8")
    policy = (ROOT / "Include/LanRemote/Media/Detail/EncoderControl.hpp").read_text(encoding="utf-8")
    media = ROOT / "Src/LanRemote/Platform/Windows/Runtime"
    ordered(policy, "auto CanPrepareDevice(", "!Video.Software && Video.Chroma == VideoChroma::Yuv420",
            "&& Video.Color == VideoColor::Sdr")
    ordered(endpoint, "struct ReceiverDevice", "Guard(Mutex);", "Ready = std::move(Device);",
            "if (!Ready)", "detail::QueryAdapterLuid(Decoder)", "!Adapter || *Adapter != Luid",
            "!Native || FAILED(Native->GetDeviceRemovedReason())", "gst_d3d11_context_new(Ready.get())",
            "gst_element_set_context(Pipeline, Context);", "gst_context_unref(Context);",
            "if (!detail::CanPrepareDevice(Video))", "std::make_shared<ReceiverDevice>()",
            "Weak = std::weak_ptr(Result)", "if (Weak.expired())", "gst_d3d11_device_new(",
            "if (auto Target = Weak.lock())", "Guard(Target->Mutex);", "Target->Device = std::move(Device);",
            "auto Prepared = std::move(Options.PreparedDevice)", "detail::CanPrepareDevice(Options.Video)",
            'std::string_view(Plan.Factory).starts_with("d3d11")', "Prepared->Attach(Pipeline, MediaElement);")
    for filename in ("ViewerHandshake.cpp", "ViewerStreams.cpp"):
        text = (media / filename).read_text(encoding="utf-8")
        ordered(text, "auto PreparedDevice = media::PrepareReceiverDevice(",
                "ViewSetup.PreparedDevice = std::move(PreparedDevice);")
    print("CHECKED weak publication, two viewer requests, device move and adapter check")

    # One job per request. A successful weak lock keeps a local strong reference until publication.
    begin, check, lock, end = z.Ints("request_started preparation_check weak_lock last_owner_drop")
    order = z.And(begin >= 0, begin < check, check < lock, end > begin, z.Distinct(check, lock, end))
    verify("the preliminary weak check cannot justify later publication",
           z.And(order, check < end), lock < end, counterexample=True)
    made, ok, live, known, context = z.Bools("made eligible live known context")
    put, first, second = z.Ints("publish first_move second_move")
    # The local worker may finish after cancellation. Only moves by a live owner count as takes.
    schedule = z.And(order, lock < put, begin < first, first < second, z.Distinct(first, second, put, end))
    posted = z.And(made, lock < end)
    take1 = z.And(posted, put < first, first < end)
    take2 = z.And(posted, first < put, put < second, second < end)
    verify("at most one receiver can take the published object", schedule, z.Not(z.And(take1, take2)))
    verify("dropping the ticket before locking leaves no take",
           z.And(schedule, end < lock), z.Not(z.Or(take1, take2)))
    verify("a worker finishing after the last owner cannot feed a pipeline",
           z.And(schedule, put > end), z.Not(z.Or(take1, take2)))
    verify("a single move cannot take a future publication",
           z.And(schedule, first < put), z.Not(take1))
    verify("copying a ticket does not imply that its first move received the device",
           z.And(schedule, take2), take1, counterexample=True)
    dev, decoder = z.Ints("device_luid decoder_luid")
    install = z.And(take1, ok, live, known, dev == decoder, context)
    reject = z.Or(z.Not(known), z.Not(live), z.Not(ok), dev != decoder)
    verify("missing, removed or mismatched adapter cannot be installed",
           z.And(schedule, reject), z.Not(install))
    verify("checking only decoder family can bind a different adapter",
           z.And(schedule, take1, ok, live, known, context), dev == decoder, counterexample=True)


def frame_activity(verify):
    """Sequential pad, nonnegative times. A concurrent telemetry read need not be a snapshot."""
    src = (ROOT / "Include/LanRemote/Media/Detail/FrameActivity.hpp").read_text(encoding="utf-8")
    ordered(src, "(Slot + Count - 1) % Count", "Times_[Slot].store(Now", "Next_.store((Slot + 1) % Count",
            "Previous <= 0 || Now < Previous || Now - Previous > GapUs", "Active_ = false;",
            "Active_ && Now - Notified_ < 33'000", "Notified_ = Now;",
            "const auto Start = Next_.load(", "Times_[(Start + I) % Count]", "T < Times[Used - 1]",
            "if (!Ordered)", "std::sort(", "Count = 32;", "GapUs = 150'000;")
    print("CHECKED frame ring size, notification interval, gap reset and sort fallback")
    total, i, j = z.Ints("written earlier_index later_index")
    ring = z.And(total >= 0, i >= 0, j > i, j < 32)
    # Sequence numbers start at zero. Negative generations stand for unused slots.
    epoch = total - 32 + i
    verify("each ring position contains its latest generation after writes quiesce",
           z.And(ring, epoch >= 0),
           z.And(epoch % 32 == (total % 32 + i) % 32, epoch < total, epoch + 32 >= total))
    verify("no two positions in a full frame scan name the same slot", ring,
           (total + i) % 32 != (total + j) % 32)
    verify("predecessor slot contains the prior frame across wrap",
           z.And(ring, total > 0), (total % 32 + 31) % 32 == (total - 1) % 32)
    verify("one overwrite after reading the start can put the newest frame first",
           z.And(ring, total >= 32, i == 0), epoch + 32 <= total - 32 + j, counterexample=True)
    # Even after sorting, reading a slot before and another after two overwrites can omit a generation.
    verify("a concurrent ring scan need not equal any contiguous history",
           z.And(ring, total >= 32, i == 0, j == 1),
           total - 32 + j + 32 - epoch < 32, counterexample=True)
    last, prev, now = z.Ints("last_notice previous_frame next_frame")
    ordered_clock = z.And(0 < last, last <= prev, prev <= now, now < 2**63)
    gap = now - prev > 150_000
    active = z.Bool("already_active")
    send = z.And(z.Not(gap), z.Or(z.Not(active), now - last >= 33_000))
    verify("a long pause cannot trigger at the first new frame", z.And(ordered_clock, gap), z.Not(send))
    verify("continuous active notices are at least 33ms apart", z.And(ordered_clock, active, send),
           now >= last + 33_000)
    verify("notification at exactly 33ms is not suppressed on a continuous stream",
           z.And(ordered_clock, now == last + 33_000), send)


def discovery(verify):
    """A Dart isolate has no yield between the generation check and transferring ownership."""
    src = (MOBILE / "udp_lan_discovery.dart").read_text(encoding="utf-8")
    ordered(src, "bool _Listen(", "if (_Disposed || Gen != _Generation)", "Socket.close();",
            "return false;", "Socket.broadcastEnabled = true;", "Socket.listen(", "return true;",
            "catch (_)", "Socket.close();", "rethrow;", "final Gen = ++_Generation;",
            "await Bind(DiscoveryPort)", "if (!_Listen(Listener, Gen)) return;", "_ListenSocket = Listener;",
            "await Bind(0)", "if (!_Listen(Probe, Gen)) return;", "_ProbeSocket = Probe;",
            "if (Gen == _Generation) Stop();", "if (Gen == _Generation) _Starting = false;",
            "if (Event != RawSocketEvent.read || !_Current(Socket)) return;", "void _Emit()",
            "if (_Controller.isClosed || _EmitTimer != null) return;", "Timer(const Duration(milliseconds: 16)",
            "void Stop()", "++_Generation;", "_EmitTimer?.cancel();", "_ProbeSocket?.close();",
            "_ProbeSocket = null;", "_ListenSocket?.close();", "_ListenSocket = null;")
    ordered(src, "if (Cleaned.length <= 32)", "utf8.encode(Cleaned)", "if (Encoded.length <= 96)",
            "var End = 96;", "while ((Encoded[End] & 0xc0) == 0x80)", "End--;",
            "utf8.decode(Encoded.sublist(0, End))")
    print("CHECKED generation checks, socket transfer, notification deadline and UTF-8 cut")
    gen, stops, restarts = z.Ints("generation cancellations restarts")
    history = z.And(gen >= 1, stops >= restarts, restarts >= 0, gen + stops + restarts < 2**63)
    active = gen + stops + restarts
    stale = z.And(history, stops > 0)
    verify("a cancelled completion cannot stop or overwrite a new discovery", stale, gen != active)
    verify("running again is insufficient to identify the originating bind",
           z.And(stale, restarts == stops), gen == active, counterexample=True)

    # Each successful bind ends by closing here, or is closed by the next Stop, never both.
    configured, listened, disposed = z.Bools("broadcast_enabled listening disposed")
    stale_or_disposed = z.Or(gen != active, disposed)
    closed_here = z.If(stale_or_disposed, 1, z.If(z.And(configured, listened), 0, 1))
    owned = z.And(z.Not(stale_or_disposed), configured, listened)
    verify("including setup failures, exactly one close per returned socket",
           history, closed_here + z.If(owned, 1, 0) == 1)
    prior_close = z.If(stale_or_disposed, 1, z.If(configured, 1, 0))
    verify("old broadcast setup exception could leak a socket",
           z.And(history, z.Not(disposed), stops == 0), prior_close == 1, counterexample=True)
    first, next_event, deadline = z.Ints("first_change next_change deadline")
    burst = z.And(first >= 0, first < next_event, next_event < deadline, deadline == first + 16)
    verify("retaining an armed timer bounds the requested update deadline",
           burst, z.If(next_event < deadline, deadline, next_event + 16) <= first + 16)
    verify("restarting a timer can miss the original batch deadline",
           burst, next_event + 16 <= first + 16, counterexample=True)

    # Encoded output is well-formed. ASCII, 2-byte and 3-byte scalars take one UTF-16 unit each.
    a, b, c, d = z.Ints("one_byte two_bytes three_bytes four_bytes")
    verify("32 UTF-16 units need at most 96 UTF-8 bytes",
           z.And(a >= 0, b >= 0, c >= 0, d >= 0, a + b + c + 2*d <= 32),
           a + 2*b + 3*c + 4*d <= 96)
    start, size = z.Ints("scalar_start utf8_width")
    intersects = z.And(start >= 0, start <= 96, size >= 1, size <= 4, start + size > 96)
    # Byte i is a continuation exactly while i is strictly after this scalar's leading byte.
    end = z.IntVal(96)
    for _ in range(3):
        end = z.If(end > start, end - 1, end)
    verify("at most three backsteps reach the maximal scalar boundary before trimming",
           intersects, z.And(end == start, end + size > 96, end >= 93))
    verify("UTF-16 truncation can retain a lone surrogate encoded as a replacement",
           z.And(intersects, size == 4, start + 3 <= 96), start + 3 != 96, counterexample=True)


def directory(verify):
    """Unbounded nonnegative device counts. Flutter renders and measures real rows in separate tests."""
    src = (MOBILE / "home/home_devices_tab.dart").read_text(encoding="utf-8")
    ordered(src, "final Columns = Tablet", "(Width >= 900 ? 3 : 2)", "Scale <= 20 ? 2 : 1",
            "final Rows = (Peers.length + Columns - 1) ~/ Columns;",
            "if (I >= Peers.length) return const SizedBox.shrink();", "final Peer = Peers[I];",
            "key: ValueKey(Peer.Fingerprint)", "Card(Index * Columns + I)", "childCount: Rows",
            "if (Tablet) return SliverList", "_CardHeight(Context, Compact) + Gap")
    cards = (MOBILE.parent / "features/devices/device_cards.dart").read_text(encoding="utf-8")
    model = (MOBILE.parent / "workspace.dart").read_text(encoding="utf-8")
    ordered(model, "final Fields = (Item.Id, Item.Name, Item.Address, Item.System);",
            "final Index = Seen[Fields] ?? 0;", "Keys[Item] = (Fields, Index);",
            "Seen[Fields] = Index + 1;", "if (!Keys.containsKey(Previous)) Mark(Previous);",
            "Mark(Item);", "_Repeated[Device] ?? Device.Id")
    ordered(cards, "View.DirectoryKey(Filtered[I]): I", "final Device = Filtered[Index];",
            "key: ValueKey(View.DirectoryKey(Device))",
            "childCount: Filtered.length", "Positions[KeyValue.value]", "Bounds.crossAxisExtent >= 540",
            "Scale.scale(14) <= 14", "Scale.scale(12) <= 12", "!Model.HasDeviceIssues",
            "itemExtent: 42 + 14 * 2 + 8", "SliverList(delegate: Rows)")
    print("CHECKED mobile row mapping and desktop key, width, font and error gates")
    count, idx, row, col = z.Ints("peers index row column")
    for columns in range(1, 4):
        rows = (count + columns - 1) / columns
        live = z.And(count > 0, idx >= 0, idx < count)
        verify(f"{columns} columns: every device has one visible cell before viewport clipping",
               live, z.And(idx / columns < rows, (idx / columns)*columns + idx % columns == idx))
        verify(f"{columns} columns: valid cell identity is unique",
               z.And(live, row >= 0, row < rows, col >= 0, col < columns, row*columns + col == idx),
               z.And(row == idx / columns, col == idx % columns))
        verify(f"{columns} columns: at most one incomplete row",
               count >= 0, z.And(rows*columns >= count, rows*columns - count < columns))
    verify("rounding the row count down can hide a final device",
           z.And(count >= 2, idx == count - 1), idx / 2 < count / 2, counterexample=True)
    # A stable-key dictionary is an inverse only when the key is injective among filtered rows.
    ids = z.Function("device_id", z.IntSort(), z.IntSort())
    other = z.Int("other_index")
    pair = z.And(count >= 2, idx >= 0, idx < other, other < count)
    verify("a later duplicate key could redirect a desktop row after reordering",
           pair, ids(idx) != ids(other), counterexample=True)
    # Distinct IDs stay distinct. Among duplicate IDs use the whole tuple and the prior occurrence count.
    tag = z.Function("display_tuple", z.IntSort(), z.IntSort())
    rank = z.Function("occurrence_count", z.IntSort(), z.IntSort())
    step = z.Implies(tag(idx) == tag(other), rank(other) >= rank(idx) + 1)
    same_key = z.And(ids(idx) == ids(other), tag(idx) == tag(other), rank(idx) == rank(other))
    verify("desktop keys distinguish repeated rows including exact duplicates",
           z.And(pair, step, rank(idx) >= 0, rank(other) >= 0), z.Not(same_key))
    first, offset = z.Ints("first_visible scroll_offset")
    verify("fixed row height maps a content offset to exactly its containing row",
           z.And(count > 0, first >= 0, first < count, first*78 <= offset, offset < (first + 1)*78),
           offset / 78 == first)


def controllers(verify):
    """Serialized platform callbacks, distinct event sinks per subscription, valid encoded axes."""
    platform = ROOT / "Apps/CrossPlatform"
    android = platform / "android/app/src/main/kotlin/org/lanremote/lanremote"
    pad = (android / "GamepadState.kt").read_text(encoding="utf-8")
    bridge = (android / "GamepadBridge.kt").read_text(encoding="utf-8")
    ordered(pad, "IntArray(6) { -1 }", "Axes.fill(-1)", "Buttons or Bit else Buttons and Bit.inv()",
            "if (Next == Buttons) return null", "Buttons = Next", "val Index = Channel - 1",
            "if (Axes[Index] == Value) return false", "Axes[Index] = Value")
    ordered(bridge, "Array(4) { GamepadState() }", "override fun onListen(", "States.forEach { it.Reset() }",
            "Sink = Events", "override fun onCancel(", "Sink = null", "onInputDeviceRemoved(",
            "States[Slot].Reset()", "fun HandleMotionEvent(", "if (Sink == null) return true",
            *(f"EmitAxis(Slot, {i}," for i in range(1, 7)), "and 0xffff", "val Target = Sink ?: return",
            "if (Sink === Target) Target.success(Payload)")
    ios = (platform / "ios/Runner/LanRemoteActivity.swift").read_text(encoding="utf-8")
    ordered(ios, "lazy var Rumble = UIImpactFeedbackGenerator(", "case \"rumble\":",
            "if CHHapticEngine.capabilitiesForHardware().supportsHaptics {", "Rumble.impactOccurred()",
            "Rumble.prepare()", "Result(true)", "Result(false)")
    print("CHECKED Android subscription reset and axis channels, iOS lazy haptic lifetime and fallback")
    slot, axis, other, channel = z.Ints("slot channel other_slot other_channel")
    legal = z.And(0 <= slot, slot < 4, 1 <= axis, axis <= 6)
    pair = z.And(legal, 0 <= other, other < 4, 1 <= channel, channel <= 6)
    verify("different axes or slots have distinct state cells",
           z.And(pair, slot*6 + axis - 1 == other*6 + channel - 1), z.And(slot == other, axis == channel))
    value = z.Int("encoded_axis")
    encoded = z.And(legal, value >= 0, value <= z.If(axis <= 4, 65535, 255))
    verify("an initial zero cache can suppress the first sample", encoded, value != 0, counterexample=True)
    verify("the reset sentinel cannot suppress an initial sample", encoded, value != -1)
    mask, button = z.BitVecs("buttons button", 16)
    down = z.Bool("pressed")
    event = lambda m: z.If(down, m | button, m & ~button)
    one = z.And(button != 0, button & (button - 1) == 0)
    verify("repeated gamepad press or release is idempotent", one, event(event(mask)) == event(mask))
    verify("a gamepad button change cannot alter a different button", one,
           event(mask) & ~button == mask & ~button)
    old, new = z.Ints("posted_sink current_sink")
    replaced = z.And(old > 0, new > 0, old != new)
    verify("checking only that a subscription exists can target the wrong sink", replaced,
           z.Not(new > 0), counterexample=True)
    verify("retired sink identities are rejected", replaced, z.Not(z.And(old == new, new > 0)))
    uses, accepted = z.Ints("calls supported_calls")
    life = z.And(uses >= 0, accepted >= 0, accepted <= uses)
    creations = z.If(accepted > 0, 1, 0)
    verify("unsupported haptic calls alone do not initialize a generator",
           z.And(life, accepted == 0), creations == 0)
    verify("lazy haptics allocate at most one generator per bridge on the main thread",
           life, z.And(creations <= 1, creations <= accepted))


def relay(verify):
    """Model the two waiting slots separately from the producer and writer buffers."""
    android = ROOT / "Apps/CrossPlatform/android/app/src/main/kotlin/org/lanremote/lanremote/phonehost"
    queue = (android / "FrameRelay.kt").read_text(encoding="utf-8")
    ipc = (android / "DaemonIpc.kt").read_text(encoding="utf-8")
    service = (android / "PhoneHostService.kt").read_text(encoding="utf-8")
    ordered(queue, "Input.readInt()", "if (Size !in 0..Limit) return false", "Input.readFully(Bytes, 0, Size)",
            "Type = Tag", "Length = Size", "val Spare = Bytes", "Bytes = Source.Bytes", "Source.Bytes = Spare",
            "arrayOf(DaemonFrame(), DaemonFrame())", "if (Closed || !Current())", "if (!Config && !Key)",
            "State.Requested) return Result.Skip", "Video = State.Requested", "return Result.RequestKey",
            "if (Config || Count == Pending.size)", "for (I in Count - 1 downTo 0)",
            "Old.Type == VideoType && (Config || Old.Flags() and 1 == 0)", "Changed.await()",
            "if (Closed || !Current())", "Pending[Count++].TakeFrom(Frame)", "Output.TakeFrom(Pending[0])",
            "Remove(0)", "Closed = true", "Count = 0", "Video = State.Ready", "Changed.signalAll()")
    ordered(ipc, "class Connection(", "var Info: Display? = null", "if (Frame.Length < 5) return false",
            "Info = Display(", "Owner.getAndSet(Next)?.Close()", "Owner.compareAndSet(Link, null)")
    ordered(service, "daemon.Attach(server.accept())", "fallback?.Reset()", "Thread({ handleDaemonSocket(Link)",
            "val Current = { running.get() && daemon.Active === Link }", "Link.Read(Frame)", "if (!Current())",
            "Queue?.Offer(Frame, Current)", "Link.Send(PhoneHostCrypto.MSG_KEYFRAME", "daemon.Detach(Link)",
            "val Queue = FrameRelay(", "while (Queue.Take(Frame))", "channel.writeFrameSlice(",
            "Queue.Close()", "fallback?.Close()", "controllerBusy.set(false)")
    print("CHECKED loopback reader ownership, queue capacity, move sites, retry and close ordering")

    head, tail, arriving = z.Ints("queued_earlier queued_later arrival")
    order = z.And(0 <= head, head < tail, tail < arriving)
    # The old full-ring path wrote at the read cursor and advanced only the write cursor.
    old_slots = z.Store(z.Store(z.K(z.IntSort(), -1), 0, head), 1, tail)
    overwritten = z.Store(old_slots, 0, arriving)
    verify("old full ring could send a stale video frame after a replacement keyframe", order,
           z.Select(overwritten, 0) < z.Select(overwritten, 1), counterexample=True)
    n, a, b, new = z.Ints("queue_count first_kind second_kind new_kind")
    # Kinds 0,1,2,3 are video flags, 4 denotes a non-video packet.
    domain = z.And(order, n >= 0, n <= 2, a >= 0, a <= 4, b >= 0, b <= 4, new >= 0, new <= 4)
    config = z.Or(new == 1, new == 3)
    key = z.Or(new == 2, new == 3)
    def keep(kind):
        # A configuration replaces all pending video. A full ring releases dependent video for a key.
        remove = z.And(kind != 4, z.Or(config, z.And(key, n == 2, kind % 2 == 0)))
        return z.Not(remove)
    x, y = z.And(n > 0, keep(a)), z.And(n > 1, keep(b))
    kept = z.If(x, 1, 0) + z.If(y, 1, 0)
    # If two protected entries remain, the writer must remove at least the oldest before appending.
    taken = z.Int("writer_dequeues")
    submit = z.And(domain, taken >= 0, taken <= kept, kept - taken < 2)
    verify("accepted item fits after a writer wakeup", submit,
           z.And(kept - taken + 1 >= 1, kept - taken + 1 <= 2))
    verify("video replacement never evicts a non-video message",
           z.And(domain, n == 2, z.Or(config, key)),
           z.And(z.Implies(a == 4, x), z.Implies(b == 4, y)))
    verify("a replacement configuration leaves no earlier video in the queue",
           z.And(domain, config), z.And(z.Implies(x, a == 4), z.Implies(y, b == 4)))
    verify("full queue admits a new key without keeping an older predictive frame",
           z.And(domain, key, n == 2), z.And(z.Implies(x, a != 0), z.Implies(y, b != 0)))
    verify("a standalone sync does not discard decoder configuration",
           z.And(domain, new == 2, n == 2),
           z.And(z.Implies(a == 1, x), z.Implies(b == 1, y)))
    prior = z.If(x, head, tail)
    last_old = z.If(taken == 1, tail, prior)
    verify("after filtering or draining, remaining predecessor comes before the appended frame",
           z.And(submit, kept - taken == 1), last_old < arriving)

    read, left, right, writer = z.Ints("producer_buffer first_slot second_slot writer_buffer")
    identities = z.Distinct(read, left, right, writer)
    # Producer exchanges with the first free slot. Writer swaps with the head, then rotates on a full queue.
    enq0, enq1 = z.If(n == 0, read, left), z.If(n == 0, right, read)
    returned = z.If(n == 0, left, right)
    verify("a successful enqueue never hands out a buffer being written",
           z.And(identities, 0 <= n, n < 2), z.Distinct(enq0, enq1, returned, writer))
    after0, after1 = z.If(n == 2, right, writer), z.If(n == 2, writer, right)
    verify("a dequeue swaps the spare buffer and preserves exclusive ownership",
           z.And(identities, 0 < n, n <= 2), z.Distinct(after0, after1, read, left))

    old, replacement = z.Ints("retired_reader live_reader")
    renewed = z.And(old > 0, replacement > 0, replacement != old)
    active = z.If(replacement == old, 0, replacement)
    verify("finishing a replaced reader cannot unpublish its successor", renewed, active == replacement)
    verify("a split test and clear permits late removal despite the earlier identity check",
           renewed, z.If(old > 0, 0, replacement) == replacement, counterexample=True)


def peer_deadline(verify):
    """One serialized Hub executor. A queued completion may still report success after cancel."""
    hub = ROOT / "Services/Hub"
    src = (hub / "PeerRelay.cpp").read_text(encoding="utf-8")
    header = (hub / "PeerState.hpp").read_text(encoding="utf-8")
    ordered(header, "ControlWriteTimeout{5}", "SteadyClock::time_point Stall = SteadyClock::time_point::max();",
            "SteadyClock::time_point ControlWrite = SteadyClock::time_point::max();")
    ordered(src, "StreamFlow.Stall = SteadyClock::now() + std::chrono::seconds(15);",
            "ArmDeadline();", "co_await asio::async_write(", "StreamFlow.Stall = SteadyClock::time_point::max();",
            "std::min({ControlWrite, FromClient.Stall, FromTurn.Stall})", "std::min(Cutoff, WriteLimit())",
            "TimerArmed && Deadline.expiry() <= Next", "++TimerVersion", "Deadline.expires_at(Next)",
            "if (Ec || Self->Phase == Closed || Self->TimerVersion != Version)", "Self->TimerArmed = false",
            "Now >= Self->WriteLimit()", "Now < Self->Cutoff", "Self->ArmDeadline();",
            "Self->Phase == Waiting", "Self->Phase == Listening", "Cutoff = std::min(At, Lifetime)",
            "ControlWrite = SteadyClock::now() + ControlWriteTimeout;", "ArmDeadline();",
            "co_await WriteFrame(Tls, std::move(Next));", "ControlWrite = SteadyClock::time_point::max();")
    print("CHECKED Hub shared deadline, progress, write completion and stale callback guards")

    def minimum(x, y):
        return z.If(x <= y, x, y)

    idle, limit, control, tx, rx, old_wake, now = z.Ints("idle lifetime control client turn wake now")
    armed = z.Bool("armed")
    maximum = 2**63 - 1
    domain = z.And(*[z.And(x >= 0, x <= maximum) for x in (idle, limit, control, tx, rx, old_wake)],
                   now >= 0, now < maximum)
    cutoff = minimum(idle, limit)
    writes = minimum(control, minimum(tx, rx))
    next_due = minimum(cutoff, writes)
    wake = z.If(z.And(armed, old_wake <= next_due), old_wake, next_due)
    verify("a Hub wake is never scheduled later than any active limit", domain,
           z.And(wake <= idle, wake <= limit, wake <= control, wake <= tx, wake <= rx))
    verify("extending one active limit cannot require an earlier wake",
           z.And(domain, armed, old_wake <= next_due), wake == old_wake)
    verify("a newly shorter write limit advances an armed wake",
           z.And(domain, armed, tx < old_wake, tx < cutoff), wake <= tx)
    expire = z.Or(writes <= now, now >= cutoff)
    verify("an early callback with all current limits in the future rearms",
           z.And(domain, now >= wake, now < next_due), z.Not(expire))
    verify("a stalled direction cannot be hidden by activity on the other",
           z.And(domain, now < cutoff, now < control, now < tx, rx <= now), expire)
    verify("a completed direction cannot mask the absolute lifetime",
           z.And(domain, limit <= now, tx == maximum), expire)
    # The old control timer's expiry did not change on cancel. A ready success cannot be unsent.
    complete = z.And(domain, old_wake <= now, now < cutoff, control == maximum, tx > now, rx > now)
    timer_expiry = z.Int("unchanged_expiry")
    verify("previous timer identity check can close a completed write",
           z.And(complete, timer_expiry == old_wake), timer_expiry != old_wake, counterexample=True)
    verify("a completed write cannot close the current healthy peer on a queued success", complete,
           z.Not(expire))


def workspace_cache(verify):
    viewer = (ROOT / "Src/LanRemote/Controller/Viewer.cpp").read_text(encoding="utf-8")
    runner = ROOT / "Apps/CrossPlatform/linux/runner"
    bridge = (runner / "WorkspaceBridge.cpp").read_text(encoding="utf-8")
    local = (runner / "WorkspaceValues.cpp").read_text(encoding="utf-8")
    ordered(viewer, "Published.Peers = Trust.Peers();", "auto Next = Live;",
            "Next.PeerRevision != Published.PeerRevision;", "Next.Peers = Trust.Peers();",
            "Lock(SnapshotMutex);", "if (!Changed)", "Next.Peers.swap(Published.Peers);",
            "Published = std::move(Next);", "Save(Next);", "Trust = std::move(Next);",
            "++Live.PeerRevision;", "const bool Removed = Trust.Revoke(Id);", "if (Removed)",
            "++Live.PeerRevision;", "TrustSavePending = true;", "Save(Trust);")
    if "Live.Peers" in viewer or viewer.count("++Live.PeerRevision") != 2:
        raise AssertionError("recheck viewer trust mutations")
    ordered(bridge, "if (!Listening || Closing || !Client)", "SameWorkspace(LastValue, Next)",
            "Local.Connected(", "Current = Client->ReadSnapshot();", "Local.Discover(")
    ordered(local, "Nearby_ =", "Rows_.reset();", "LastConnected_[Peer] = At;", "Rows_.reset();",
            "if (Rows_ && PeerRevision_ == State.PeerRevision)", "return fl_value_ref(Rows_.get());",
            "Rows_.reset(g_steal_pointer(&List));", "PeerRevision_ = State.PeerRevision;",
            "auto SameWorkspace(", "return fl_value_equal(Previous, Next);",
            "Before != After && !fl_value_equal(Before, After)")
    ordered(viewer, "void Publish(bool Notify = true)", "Published = std::move(Next);",
            "if (Notify && Options.Changed && !Closing)", "Options.Changed();",
            "void StartStreaming(", "Phase(Phase::Streaming);",
            "if (!PreviousRemote)", "StartStreaming(Op, Address, std::move(Stats));",
            "else if (Clock::now() - *MissingRtpSince >= 4s)", "Live.Video = std::move(Stats);",
            "Publish(Options.NotifyVideoStats);")
    if viewer.count("Publish(Options.NotifyVideoStats)") != 1 or "State.Video" in local or \
            "Next.Video" in bridge or "Current.Video" in bridge or "Options.NotifyVideoStats = false" not in bridge:
        raise AssertionError("recheck Linux stats consumers before skipping heartbeat notifications")
    print("CHECKED Linux snapshot publication, telemetry, invalidation and equality fallback")

    # One writer. A list is an abstract value, independent of storage address and capacity.
    prior, old, new, revision = z.Ints("peers_published peers_current peers_next revisions")
    remembered, saved, revoked = z.Bools("remember persisted removed")
    changed = z.Or(z.And(remembered, saved), revoked)
    current = z.If(changed, new, old)
    valid = z.And(revision >= 0, z.Implies(revision == 0, old == prior), z.Not(z.And(remembered, revoked)))
    advances = revision + z.If(changed, 1, 0)
    # Count mutations since the last publication, not signed differences of wrapped counters.
    published = z.If(advances % 2**64 == 0, prior, current)
    verify("a Linux publication contains the current list before revision wrap",
           z.And(valid, advances < 2**64), published == current)
    verify("revision equality without a bound permits an obsolete list",
           z.And(valid, advances == 2**64), published == current, counterexample=True)
    verify("failed persistence keeps the old list on remember, not on local revoke",
           z.And(valid, z.Not(saved)), current == z.If(revoked, new, old))

    clean, adjacent, connected = z.Bools("cached discovered connected")
    old_local, new_local, cached = z.Ints("local_devices next_devices cached_rows")
    rows = z.Function("device_rows", z.IntSort(), z.IntSort(), z.IntSort())
    # Local callbacks invalidate even when the final device data would compare equal.
    reusable = z.And(clean, z.Not(z.Or(adjacent, connected)), advances == 0)
    domain = z.And(valid, advances < 2**64,
                   z.Implies(clean, cached == rows(prior, old_local)),
                   z.Implies(z.Not(z.Or(adjacent, connected)), old_local == new_local))
    exact = rows(current, new_local)
    verify("Linux cached rows equal rebuilding on every publication", domain,
           z.If(reusable, cached, exact) == exact)
    verify("peer revision alone misses nearby list updates", z.And(domain, clean, advances == 0, adjacent),
           cached == exact, counterexample=True)
    shared, equal, suffix = z.Bools("same_object equal_value equal_rest")
    verify("skipping a shared immutable field preserves a map comparison",
           z.Implies(shared, equal), z.And(z.Or(shared, equal), suffix) == z.And(equal, suffix))
    first, ended, subscribed = z.Bools("first_pong terminal observes_stats")
    heartbeat = z.Not(z.Or(first, ended))
    notify = z.Or(z.Not(heartbeat), subscribed)
    verify("stream start and terminal state remain observable for both policies",
           z.Or(first, ended), notify)
    verify("a stats-only refresh is silent for the GTK consumer",
           z.And(heartbeat, z.Not(subscribed)), z.Not(notify))
    verify("a telemetry subscriber retains every heartbeat", subscribed, notify)


def device_cache(verify):
    directory = (MOBILE / "device_directory.dart").read_text(encoding="utf-8")
    store = (MOBILE / "device_identity.dart").read_text(encoding="utf-8")
    detail = (MOBILE / "device/device_detail_page.dart").read_text(encoding="utf-8")
    home = (MOBILE / "home/home_device_sync.dart").read_text(encoding="utf-8")
    ordered(store, "ReadAfterWrites(", "final Pending = _Changes[Key];", ".then((_) => Read(Key))",
            "WriteCurrent(", "_Serialize(Key, () => _Write(Key, Value()))", "final Before = _Changes[Key]",
            ".then((_) => Action());", "_Changes[Key] = Next;", "await Next;",
            "if (identical(_Changes[Key], Next)) _Changes.remove(Key);")
    ordered(directory, "_Loading ??= _Load()", "Store.ReadAfterWrites('directory')",
            "Store.ReadAfterWrites(Key)", "_Queued.putIfAbsent(", "Store.WriteCurrent(",
            "_Queued.remove(Key);", "jsonEncode(Snapshot())", "void Cancel()", "Opened = null;",
            "Link?.Close();", "_Requests[Key]?.call();", "_Requests[Key] = Cancel;",
            "identical(_Requests[Key], Cancel)", "await Peer.Open(Identity);",
            "if (!Current()) return Fallback;", "await Link.Send(Kind, Body);",
            "if (!Current()) return Fallback;", "await Link.Read(",
            "return Current() ? Publish(Reply) : Fallback;", "if (Current()) _Requests.remove(Key);",
            "Cancel();", "Future<void> RemoveDevice(",
            "await Loading;", "_Requests.remove((Kind, Fingerprint))", "Labels.remove(", "Thumbnails.remove(",
            "HostSpecs.remove(", "Save(Labels)")
    ordered(detail, "mounted && Visit == _Visit", "_Visit++;", "Old.Peer.Fingerprint !=",
            "_SelectPeer();", "if (Next == _View) return;", "final Visit = _Visit;",
            "await Fetch();", "if (!_Current(Visit)) return;", "_Specs = Result;",
            "if (_Current(Visit)) setState(() => _LoadingSpecs = false);")
    ordered(directory, "_Refresh ??=", "_RefreshDevices(", "_Refresh = null;", "var Snapshot = Devices()",
            "Future<void> Worker()", "if (!identical(Snapshot, List))", "Next = 0;",
            "final Peer = List[Next++];", "if (!Started.add(Peer)) continue;", "await Probe(Armed, Identity)",
            "I < 3; I++) Worker()", "if (Seen.contains(Peer))")
    ordered(home, "_Directory.Refresh(",
            "final Snapshot = _Devices;", "identical(Snapshot, _Devices) || _Devices.contains(Peer)")
    print("CHECKED Dart queued writes, device removal, single refresh and active page guard")

    # One owner's cache for one storage key. Revisions represent whole maps, including deleted rows.
    saved, inflight, latest = z.Ints("saved writing latest")
    queued, writing, success = z.Bools("queued outstanding write_ok")
    def valid(disk, active, payload, pending, live):
        return z.And(0 <= disk, disk <= live,
                     z.Implies(active, z.And(disk <= payload, payload <= live)),
                     z.Implies(z.Not(pending), live == z.If(active, payload, disk)))
    domain = valid(saved, writing, inflight, queued, latest)
    verify("a burst adds one waiting write regardless of prior work", domain,
           valid(saved, writing, inflight, True, latest + 1))
    verify("capturing a queued snapshot keeps the newest state in flight",
           z.And(domain, queued, z.Not(writing)), valid(saved, True, latest, False, latest))
    verify("a successful write cannot drop a later update",
           z.And(domain, writing), valid(inflight, False, inflight, queued, latest))
    disk = z.If(success, inflight, saved)
    verify("even a failed first write leaves a queued update eligible for a successful retry",
           z.And(domain, writing, queued), valid(disk, True, latest, False, latest))
    verify("a failed last write is not a durability guarantee",
           z.And(domain, writing, z.Not(queued), z.Not(success)), disk == latest, counterexample=True)
    load, remove = z.Ints("load_done remove_at")
    times = z.And(load >= 0, remove >= 0, load != remove)
    verify("an old pending read can resurrect a removed key", times, load < remove, counterexample=True)
    verify("waiting for an active load orders removal after publication", times,
           z.If(load >= remove, load + 1, remove) > load)

    # Each new operation uses a fresh token. Completion can touch only the current token.
    old, current, owner = z.Ints("old_token current_token request_owner")
    valid_tokens = z.And(0 < old, old < current, z.Or(owner == 0, owner == current))
    release = z.If(owner == old, 0, owner)
    verify("a superseded completion cannot remove the new request", valid_tokens, release == owner)
    verify("unconditional cleanup can remove a newer request", z.And(valid_tokens, owner == current),
           0 == owner, counterexample=True)
    visit, active, peer_then, peer_now = z.Ints("visit active id_at_start current_id")
    aba = z.And(visit >= 0, active >= visit + 2, peer_then == peer_now)
    verify("fingerprint alone accepts an earlier visit after switching back", aba,
           z.Implies(peer_then == peer_now, visit == active), counterexample=True)
    mounted, running, same_list, still_here = z.Bools("mounted refreshing unchanged present")
    verify("stale device data and its loading flag cannot be published after a return", aba,
           z.Not(z.And(mounted, visit == active)))
    starts = z.If(running, 0, 1)
    verify("a concurrent refresh shares at most one active operation", z.BoolVal(True),
           starts + z.If(running, 1, 0) == 1)
    verify("a preserved immutable device list permits skipping an identity scan",
           z.Implies(same_list, still_here), z.Or(same_list, still_here) == still_here)


def session_tools(verify):
    runner = ROOT / "Apps/CrossPlatform/windows/runner"
    tool = (runner / "SessionQualityWindow.cpp").read_text(encoding="utf-8")
    native = ROOT / "Src/LanRemote/Platform/Windows"
    ordered((runner / "Win32Window.cpp").read_text(encoding="utf-8"),
            "case WM_ACTIVATE:", "LOWORD(Wparam) != WA_INACTIVE && ChildContent && IsWindowVisible(Hwnd)",
            "SetFocus(ChildContent);")
    ordered(tool, "set_impeller_switch(flutter::ImpellerSwitch::Disabled)", "bool SessionQualityWindow::OnCreate()",
            "Closing_ = false;", "Alive_ = std::make_shared<std::atomic_bool>(true);",
            "SetChildContent(Controller->view()->GetNativeWindow(), false);", "PanelEngaged = true;",
            "SetLocalPanel(Tool, false);", "SetNextFrameCallback(", "Alive = Alive_",
            "Alive->load(std::memory_order_acquire) && Tool && IsWindow(Tool)",
            "ShowWindow(Tool, SW_SHOWNA);", "void SessionQualityWindow::OnDestroy()",
            "if (!Tool)", "Alive_->store(false,", "Tool = nullptr;", "std::exchange(PanelEngaged, false)",
            "SetLocalPanel(nullptr, Restore && IsWindow(Owner));", "Commands->SetMethodCallHandler(nullptr);",
            "Events->SetStreamHandler(nullptr);", "SetChildContent(nullptr);", "Controller.reset();",
            "if (Message == WM_CLOSE)", "if (Closing_)", "Closing_ = true;", "Alive_->store(false,",
            "Destroy();")
    ordered((native / "Desktop/SessionThread.cpp").read_text(encoding="utf-8"), "SessionWindow::SetToolPane(",
            "std::exchange(Self.ToolPane, nullptr)", "Self.DismissPanel(RestoreFocus);",
            "Self.ToolPane = Target;", "if (Lifetime->OnUiThread())", "Lifetime->PostUiTask(Apply);")
    loop = (native / "Runtime/ViewerSession.cpp").read_text(encoding="utf-8")
    ordered(loop, "Attempt.PresentationFailed)", "Attempt.Reuse || Attempt.KnowsVideoSwitch",
            "Attempt.Authenticated && Attempt.Wire->Open() && !Current->Stopped && !Closing",
            "Current->Machine.Restart();", "Current->Ready = false;",
            "catch (const media::VideoPresentationError& Error)", "if (!Current->Stopped)",
            "Attempt.PresentationFailed = true;", "Attempt.Retry = Current->Ready ||",
            "Loop.StartupAv1 && Loop.Quality.Codec == VideoCodec::Av1", "LowerViewerQuality(Loop, Status)",
            "HandleViewerRollback(Loop, Attempt);", "CleanupViewerAttempt(Loop, Attempt)")
    ordered((native / "Runtime/ViewerQuality.cpp").read_text(encoding="utf-8"), "if (Loop.Rollback &&",
            "!Attempt.AuthorizationLost", "Loop.Quality = Loop.Rollback->Quality;",
            "Loop.SelectedDisplay = Loop.Rollback->Display;", "Current->QualityPolicy = Loop.Rollback->Policy;",
            "Loop.Rollback.reset();", "Attempt.Retry = true;", "Attempt.AdvanceRoute = false;")
    print("CHECKED tool callback lifetime, release request order and presentation failure branch")

    # Only models the activation message. SetChildContent has its own explicit TakeFocus option.
    active, visible, child = z.Bools("activating window_visible child_present")
    focus = z.And(active, child, visible)
    verify("a hidden activation could request focus in the old base window",
           z.And(active, z.Not(visible)), z.Not(child), counterexample=True)
    verify("a hidden or deactivating window does not focus its child on WM_ACTIVATE",
           z.Or(z.Not(visible), z.Not(active)), z.Not(focus))
    verify("a visible window with a child still focuses it on activation",
           z.And(visible, active, child), focus)

    # UI callbacks are serial. One first-frame token per Open, never reset to true.
    open_at, closed_at, reopened_at, callback = z.Ints("open_at closed_at reopened_at callback")
    domain = z.And(0 <= open_at, open_at < closed_at, closed_at < reopened_at, callback >= open_at)
    handle = z.Or(callback < closed_at, callback >= reopened_at)
    live_token = callback < closed_at
    verify("an old first frame cannot show a reopened tool", domain,
           z.Implies(z.And(live_token, handle), callback < closed_at))
    verify("testing just a valid HWND can show a new panel on a delayed old frame",
           z.And(domain, callback >= reopened_at), z.Not(handle), counterexample=True)
    engaged, notified, controller, has_tool = z.Bools("attached notified controller hwnd")
    initial = z.And(has_tool, engaged, controller, z.Not(notified))
    def close(h, e, c, sent):
        signal = z.And(h, e)
        return z.BoolVal(False), z.And(e, z.Not(h)), z.And(c, z.Not(h)), sent + z.If(signal, 1, 0)
    first = close(has_tool, engaged, controller, z.If(notified, 1, 0))
    again = close(*first)
    verify("two closes of an attached popup produce one detach request",
           initial, z.And(again[3] == 1, z.Not(again[1]), z.Not(again[2])))
    posted, released, handled = z.Ints("posted released handled")
    queued = z.And(posted >= 0, posted < released, posted < handled)
    verify("asynchronous focus handoff need not run before view destruction",
           queued, handled < released, counterexample=True)

    # Retry decision only. Cleanup may still terminate for lack of a live connection or time budget.
    ready, fallback, rollback, lost, stopped, sent = z.Bools("ready av1_fallback backup lost stopped sent")
    recover = z.And(z.Not(stopped), z.Or(ready, fallback))
    restore = z.And(rollback, z.Not(z.Or(sent, stopped, lost)))
    retry = z.Or(restore, recover)
    ordinary = z.Not(z.Or(stopped, fallback, rollback))
    verify("without an AV1 downgrade or pending switch only an established renderer may retry",
           ordinary, retry == ready)
    verify("an immediate second failure cannot repeatedly restart an ordinary renderer",
           z.And(ordinary, z.Not(ready)), z.Not(retry))
    verify("a stopped viewer cannot initiate a presentation retry", stopped, z.Not(retry))
    verify("rollback cannot override a lost authorization", lost, z.Not(restore))



def run(verify):
    receiver(verify)
    frame_activity(verify)
    discovery(verify)
    directory(verify)
    workspace_cache(verify)
    device_cache(verify)
    session_tools(verify)
    controllers(verify)
    relay(verify)
    peer_deadline(verify)
