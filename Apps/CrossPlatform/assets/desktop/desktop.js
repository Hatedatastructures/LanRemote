'use strict';
const Video = document.getElementById('desktop');
let Connection, InputChannel, InputAllowed = false, Generation = 0, StatsTimer, DisconnectTimer;
let FrameHandle = 0, AbortIce = null;
function Report(Type, Value) { DesktopUi.postMessage(JSON.stringify({type:Type, value:Value, generation:Generation})); }
function EndDesktop() {
  InputAllowed = false;
  window.ReleaseInput?.();
  clearInterval(StatsTimer);
  StatsTimer = null;
  clearTimeout(DisconnectTimer);
  DisconnectTimer = null;
  if (AbortIce) { const StopIce = AbortIce; AbortIce = null; StopIce(); }
  if (FrameHandle && Video.cancelVideoFrameCallback) {
    try { Video.cancelVideoFrameCallback(FrameHandle); } catch (_) {}
  }
  FrameHandle = 0;
  if (InputChannel) {
    try { InputChannel.close(); } catch (_) {}
    InputChannel = null;
  }
  if (Connection) {
    Connection.ontrack = null;
    Connection.ondatachannel = null;
    Connection.onconnectionstatechange = null;
    try { Connection.close(); } catch (_) {}
    Connection = null;
  }
  Video.onloadeddata = null;
  Video.onplaying = null;
  Video.classList.remove('live');
  const Stream = Video.srcObject;
  if (Stream && typeof Stream.getTracks === 'function') {
    for (const Track of Stream.getTracks()) {
      try { Track.stop(); } catch (_) {}
    }
  }
  Video.srcObject = null;
}
function CheckedOffer(Sdp, Peer, Relayed) {
  let Candidates = 0;
  for (const Line of Sdp.split(/\r?\n/)) {
    if (Line.startsWith('c=') && !['c=IN IP4 0.0.0.0','c=IN IP4 '+Peer].includes(Line))
      throw Error('视频地址与已认证主机不符。');
    if (Line.startsWith('a=remote-candidates:'))
      throw Error('主机的媒体地址格式不兼容。');
    if (!Line.startsWith('a=candidate:')) continue;
    const Fields = Line.split(/\s+/);
    const Port = Number(Fields[5]);
    if (Fields[1] !== '1' || Fields[2].toLowerCase() !== 'udp' || Fields[4] !== Peer ||
        !Number.isInteger(Port) || Port < 1024 || Port > 65535 ||
        (Relayed ? Fields[7] !== 'relay' : Fields[7] !== 'host'))
      throw Error('视频候选地址与已核验的路径不符。');
    Candidates++;
  }
  if (!Candidates) throw Error('主机没有提供可用的局域网视频地址。');
}
function AnswerForHost(Sdp, Local, Relay) {
  const Exact = [], Fallback = [], BaseLines = [];
  const SeenExact = new Set(), SeenFallback = new Set();
  for (const Line of Sdp.trimEnd().split(/\r?\n/)) {
    if (Line.startsWith('a=rtcp:') || Line.startsWith('a=remote-candidates:') || Line === 'a=ice-lite') continue; // The negotiated video uses rtcp-mux.
    if (Line.startsWith('a=candidate:')) {
      const F = Line.split(/\s+/);
      if (F[1] !== '1' || F[2].toLowerCase() !== 'udp') continue;
      const PortKey = `${F[5]}/${F[7]}`;
      if (Relay) {
        if (F[7] === 'relay' && F[4] === Relay && !SeenExact.has(PortKey) && Exact.length < 4) {
          SeenExact.add(PortKey);
          Exact.push(F.slice(0, 8).join(' '));
        }
      } else if (F[7] === 'host') {
        if (F[4] === Local && !SeenExact.has(PortKey) && Exact.length < 4) {
          SeenExact.add(PortKey);
          Exact.push(F.slice(0, 8).join(' '));
        } else if (!SeenFallback.has(PortKey) && Fallback.length < 4 &&
            (F[4].endsWith('.local') || /^\d+\.\d+\.\d+\.\d+$/.test(F[4]))) {
          SeenFallback.add(PortKey);
          const Rewritten = F.slice(0, 8);
          Rewritten[4] = Local;
          Fallback.push(Rewritten.join(' '));
        }
      }
      continue;
    }
    if (Line.startsWith('c=')) { BaseLines.push('c=IN IP4 0.0.0.0'); continue; }
    BaseLines.push(Line);
  }
  const Chosen = Exact.length ? Exact : Fallback;
  if (!Chosen.length) throw Error('系统未提供与当前局域网匹配的 UDP 端口。');
  // Put BUNDLE ICE candidates inside the first m= section (m=video) while keeping total <= 4.
  const Out = [];
  let MediaSections = 0;
  let Inserted = false;
  for (const Line of BaseLines) {
    if (Line.startsWith('m=')) {
      if (MediaSections === 1 && !Inserted) {
        Out.push(...Chosen);
        Inserted = true;
      }
      MediaSections++;
    }
    Out.push(Line);
  }
  if (!Inserted) Out.push(...Chosen);
  return Out.join('\r\n') + '\r\n';
}
async function StartDesktop(Sdp, Host, Local, Epoch, IceServer = null) {
  EndDesktop(); Generation = Epoch;
  const Pc = Connection = new RTCPeerConnection({iceServers:IceServer ? [IceServer] : [],
    iceTransportPolicy:IceServer ? 'relay' : 'all',bundlePolicy:'max-bundle',rtcpMuxPolicy:'require'});
  const Current = () => Pc === Connection;
  try {
    CheckedOffer(Sdp, Host, !!IceServer);
    Pc.ontrack = Event => {
      if (Current() && Event.track.kind === 'video') {
        try {
          if ('contentHint' in Event.track) Event.track.contentHint = 'motion';
          if (Event.receiver) {
            if ('playoutDelayHint' in Event.receiver) Event.receiver.playoutDelayHint = 0;
            if ('jitterBufferTarget' in Event.receiver) Event.receiver.jitterBufferTarget = 0;
          }
        } catch (_) {}
        Video.srcObject = new MediaStream([Event.track]);
        const Reveal = () => {
          if (!Current()) return;
          Video.classList.add('live');
          Report('video', { width: Video.videoWidth, height: Video.videoHeight });
        };
        Video.onloadeddata = Reveal;
        Video.onplaying = Reveal;
        Video.play().catch(() => {});
      }
    };
    Pc.ondatachannel = Event => {
      const Channel = Event.channel;
      if (!Current() || Channel.label !== 'lanremote-input-v1' || !Channel.ordered ||
          Channel.maxRetransmits !== null || Channel.maxPacketLifeTime !== null) return;
      InputChannel = Channel;
    };
    Pc.onconnectionstatechange = () => {
      if (!Current()) return;
      const State = Pc.connectionState;
      if (State === 'connected') {
        clearTimeout(DisconnectTimer);
        DisconnectTimer = null;
      } else if (State === 'failed') {
        clearTimeout(DisconnectTimer);
        DisconnectTimer = null;
        Report('lost', 'connection-failed');
      } else if (State === 'disconnected' && !DisconnectTimer) {
        // Android WebView ICE 短暂波动时给予 3.5 秒恢复窗口，避免误判瞬断。
        DisconnectTimer = setTimeout(() => {
          DisconnectTimer = null;
          if (Current() && ['disconnected', 'failed', 'closed'].includes(Pc.connectionState)) {
            Report('lost', 'connection-disconnected');
          }
        }, 3500);
      }
    };
    await Pc.setRemoteDescription({type:'offer',sdp:Sdp});
    await Pc.setLocalDescription(await Pc.createAnswer());
    if (Pc.iceGatheringState !== 'complete') await new Promise((Resolve,Reject) => {
      let EarlyTimer = null;
      let Settled = false;
      const Cleanup = () => {
        clearTimeout(Timer);
        clearTimeout(EarlyTimer);
        Pc.removeEventListener('icegatheringstatechange', OnState);
        Pc.removeEventListener('icecandidate', OnCandidate);
        if (AbortIce === OnAbort) AbortIce = null;
      };
      const Finish = (Err) => {
        if (Settled) return;
        Settled = true;
        Cleanup();
        if (Err) Reject(Err); else Resolve();
      };
      const OnAbort = () => Finish();
      AbortIce = OnAbort;
      const Timer = setTimeout(() => {
        if (!IceServer && Pc.localDescription?.sdp?.includes('a=candidate:')) { Finish(); return; }
        Finish(Error('视频地址协商超时。'));
      }, 8000);
      function OnState() {
        if (Pc.iceGatheringState === 'complete') Finish();
      }
      function OnCandidate(Event) {
        if (IceServer || EarlyTimer) return;
        const Cand = Event.candidate?.candidate || '';
        if (Cand.toLowerCase().includes(' udp ') && Cand.includes(' typ host')) {
          EarlyTimer = setTimeout(() => Finish(), 900);
        }
      }
      Pc.addEventListener('icegatheringstatechange', OnState);
      Pc.addEventListener('icecandidate', OnCandidate);
      OnState();
    });
    if (!Current()) return;
    Report('answer',AnswerForHost(Pc.localDescription.sdp,Local,IceServer ? Host : null));
    StartMediaStats(Pc, Current);
  } catch (Failure) {
    if (Current()) {
      EndDesktop();
      Report('error',String(Failure.message || '视频协商失败。'));
    }
  }
}
function StartMediaStats(Pc, Current) {
  let LastFrames = 0, LastTime = performance.now(), LastFrameTime = LastTime;
  let Presented = 0, Previous = null, Sampling = false;
  let PrevCallbackTime = 0, FrameDeltas = [];
  function Frame(Time) {
    if (!Current()) return;
    Presented++;
    if (PrevCallbackTime > 0) {
      const Delta = Time - PrevCallbackTime;
      if (Delta > 0.5 && Delta < 1000) FrameDeltas.push(Delta);
    }
    PrevCallbackTime = Time;
    LastFrameTime = Time;
    FrameHandle = Video.requestVideoFrameCallback(Frame);
  }
  if (Video.requestVideoFrameCallback) FrameHandle = Video.requestVideoFrameCallback(Frame);
  StatsTimer = setInterval(async () => {
    if (!Current() || Sampling) return;
    Sampling = true;
    try {
      const ReportSet = await Pc.getStats();
      if (!Current()) return;
      const Now = performance.now();
      const Reports = Array.from(ReportSet.values());
      const Videos = Reports.filter(R => R.type === 'inbound-rtp' && (R.kind || R.mediaType) === 'video');
      // Prefer the currently active SSRC over a retired inbound receiver.
      Videos.sort((A, B) => (B.lastPacketReceivedTimestamp || 0) - (A.lastPacketReceivedTimestamp || 0));
      if (!Videos.length) Previous = null;
      for (const R of Videos.slice(0, 1)) {
        const Transport = ReportSet.get(R.transportId);
        const Candidates = Reports.filter(P => P.type === 'candidate-pair' &&
          P.state === 'succeeded' && (P.selected || P.nominated) &&
          (!R.transportId || !P.transportId || P.transportId === R.transportId));
        const Pair = Transport?.selectedCandidatePairId
          ? ReportSet.get(Transport.selectedCandidatePairId)
          : Candidates.length === 1 ? Candidates[0] : null;
        const Local = ReportSet.get(Pair?.localCandidateId);
        const Remote = ReportSet.get(Pair?.remoteCandidateId);
        const Relay = [Local, Remote].find(C => C?.candidateType === 'relay');
        const Protocol = (Relay ? Relay.relayProtocol : Local?.protocol || Remote?.protocol)?.toUpperCase();
        const Path = [Relay ? 'TURN' : 'WebRTC', Protocol].filter(Boolean).join(' ');
        const Key = JSON.stringify([R.id, R.ssrc, Pair?.id, Path]);
        const Time = R.timestamp ?? Now;
        const Prev = Previous?.Key === Key && Time > Previous.Time &&
          !(R.bytesReceived < Previous.R.bytesReceived || R.framesDecoded < Previous.R.framesDecoded ||
            R.packetsReceived < Previous.R.packetsReceived) ? Previous : null;
        const Delta = Name => {
          if (!Prev || !Number.isFinite(R[Name]) || !Number.isFinite(Prev.R[Name])) return null;
          const Value = R[Name] - Prev.R[Name];
          return Value >= 0 ? Value : null;
        };
        const AverageMs = (Name, Count) => {
          const Seconds = Delta(Name);
          return Seconds != null && Count > 0 ? 1000 * Seconds / Count : null;
        };
        const Frames = R.framesDecoded ?? 0;
        if (!Video.requestVideoFrameCallback && Frames > LastFrames) LastFrameTime = Now;
        const LostDelta = Delta('packetsLost'), ReceivedDelta = Delta('packetsReceived');
        const Samples = LostDelta == null || ReceivedDelta == null ? 0 : LostDelta + ReceivedDelta;
        const DecDelta = Delta('framesDecoded');
        const DecodeMs = AverageMs('totalDecodeTime', DecDelta);
        const FrameMs = AverageMs('totalProcessingDelay', DecDelta);
        const JbMs = AverageMs('jitterBufferDelay', Delta('jitterBufferEmittedCount'));
        const DroppedDelta = Delta('framesDropped');
        const Bytes = Delta('bytesReceived');
        const Bps = Bytes == null ? null : Bytes * 8000 / (Time - Prev.Time);
        const Rtt = Pair?.currentRoundTripTime;
        if (!Prev) FrameDeltas = [];
        let Low1Fps = 0, MaxGapMs = 0, P95Ms = 0, BurstFps = 0;
        if (FrameDeltas.length > 0) {
          let BurstSum = 0, BurstCount = 0;
          for (let I = FrameDeltas.length - 1; I >= 0; I--) {
            if (FrameDeltas[I] <= 150) { BurstSum += FrameDeltas[I]; BurstCount++; }
            else break;
          }
          if (BurstCount >= 1 && BurstSum > 0 && (Now - LastFrameTime) <= 350) {
            BurstFps = Math.round(BurstCount * 1000 / BurstSum);
          }
          const Sorted = FrameDeltas.slice().sort((A, B) => A - B);
          FrameDeltas = [];
          MaxGapMs = Math.round(Sorted[Sorted.length - 1]);
          P95Ms = Math.round(Sorted[Math.min(Sorted.length - 1, Math.floor(Sorted.length * 0.95))]);
          const WorstCount = Math.max(1, Math.ceil(Sorted.length * 0.01));
          let WorstSum = 0;
          for (let I = Sorted.length - WorstCount; I < Sorted.length; I++) WorstSum += Sorted[I];
          Low1Fps = Math.round(1000 / Math.max(1, WorstSum / WorstCount));
        }
        const WindowFps = Math.round(DecDelta * 1000 / Math.max(1, Now - LastTime));
        const PresentFps = Video.requestVideoFrameCallback && Prev
            ? Math.round((Presented - Prev.Presented) * 1000 / Math.max(1, Now - Prev.Now)) : null;
        Report('stats',{width:Video.videoWidth,height:Video.videoHeight,
          fps:Math.max(BurstFps, WindowFps),
          presentFps:PresentFps,
          low1Fps:Low1Fps,
          maxGapMs:MaxGapMs,
          p95Ms:P95Ms,
          decodeMs:DecodeMs,
          jbMs:JbMs,
          dropped:DroppedDelta,
          decoder:R.decoderImplementation || '',
          path:Path, frameMs:FrameMs, bps:Bps, mbps:Bps == null ? null : Bps / 1e6,
          rttMs:Number.isFinite(Rtt) && Rtt >= 0 ? 1000 * Rtt : null,
          lost:LostDelta, lossPercent:Samples > 0 ? 100 * LostDelta / Samples : null,
          mbPerMinute:Bps == null ? null : Bps * 60 / (8 * 1024 * 1024),
          age:Math.max(0,Math.round(Now-LastFrameTime)), frames:Frames});
        Previous = {Key, R, Time, Now, Presented};
        LastFrames = Frames; LastTime = Now;
      }
    } catch (_) { Previous = null; } finally { Sampling = false; }
  },250);
}

window.StartDesktop = StartDesktop;
window.EndDesktop = EndDesktop;
window.EnableInput = Value => {
  if (!Value && InputAllowed) window.ReleaseInput?.();
  InputAllowed = Value;
};
window.addEventListener('load',() => Report('ready',null));

