import 'dart:async';
import 'dart:convert';
import 'dart:typed_data';

import 'device_identity.dart';
import 'lan_link.dart';
import 'mobile_pairing.dart';
import 'turn_route.dart';

enum DesktopQuality {
  Economy(854, 480, 30, 1800),
  Low(960, 540, 30, 2800),
  Balanced(1280, 720, 60, 6000),
  High(1920, 1080, 60, 14000),
  NativeHigh(1920, 1080, 120, 24000),
  Qhd2K(2560, 1440, 60, 26000),
  Uhd4K(3840, 2160, 60, 38000);

  const DesktopQuality(this.Width, this.Height, this.Fps, this.Kbps);
  final int Width, Height, Fps, Kbps;
}

class DesktopSession {
  DesktopSession(
    this.Peer,
    this.Identity,
    this.Quality, {
    this.ViewOnly = false,
    this.UseTls = false,
    this.TargetFps,
    this.CustomWidth,
    this.CustomHeight,
    this.CustomKbps,
    this.VirtualDisplay = false,
    this.AllowPhysicalFallback = true,
    this.NativeDirect = false,
    this.PreferHevc = true,
    this.ExtendSecondScreen = false,
    this.PreferHdr10 = false,
  });
  final bool ViewOnly;
  final bool UseTls;
  final int? TargetFps;
  final int? CustomWidth;
  final int? CustomHeight;
  final int? CustomKbps;
  final bool VirtualDisplay;
  final bool AllowPhysicalFallback;
  final bool NativeDirect;
  final bool PreferHevc;
  final bool ExtendSecondScreen;
  final bool PreferHdr10;
  TurnRoute? _Turn;
  Map<String, String>? get IceServer => _Turn?.Server;
  String get RouteName => _Turn == null
      ? '局域网直连'
      : UseTls
      ? 'TURN TLS'
      : 'TURN UDP';
  final PairedDevice Peer;
  final DeviceIdentity Identity;
  final DesktopQuality Quality;
  LanLink? _Link;
  bool _Stopped = false;
  Uint8List? Resume;
  int? _PendingPrivacyBits;
  bool _PendingScaleQuery = false;
  int? _PendingScaleSet;
  int? _PendingSelectDisplay;
  Completer<void>? _Idle;
  void Function(bool PrivacyActive, bool LockOnDisconnect)? OnPrivacyReply;
  void Function(int Current, int Recommended, List<int> Values)?
  OnScreenScaleReply;

  void _Wake() {
    _Idle?.complete();
    _Idle = null;
  }

  /// 原生直连会话内动态切换主机显示器（零断连）。
  void RequestSelectDisplay(int DisplayId) {
    if (DisplayId <= 0) return;
    _PendingSelectDisplay = DisplayId;
    _Wake();
  }

  /// 请求主机开启/关闭实体隐私屏与断线自动锁屏（覆盖 O05）。
  void RequestPrivacy({
    required bool BlankDisplay,
    required bool LockOnDisconnect,
  }) {
    _PendingPrivacyBits = (BlankDisplay ? 1 : 0) | (LockOnDisconnect ? 2 : 0);
    _Wake();
  }

  /// 查询被控端当前显示器的 Windows DPI 缩放列表。
  void RequestScreenScaleQuery() {
    _PendingScaleQuery = true;
    _Wake();
  }

  /// 实时修改被控端 Windows 显示器 DPI 缩放（如 100 / 125 / 150 / 175 / 200），无需重连，断开后主机自动还原。
  void RequestScreenScaleSet(int Percent) {
    _PendingScaleSet = Percent.clamp(100, 500);
    _Wake();
  }

  void _ParseAndEmitScaleReply(Uint8List Body) {
    if (Body.length < 5) return;
    final Data = ByteData.sublistView(Body);
    final Current = Data.getUint16(0);
    final Recommended = Data.getUint16(2);
    final Count = Body[4];
    if (Body.length != 5 + Count * 2) return;
    final Values = <int>[
      for (var I = 0; I < Count; ++I) Data.getUint16(5 + I * 2),
    ];
    OnScreenScaleReply?.call(Current, Recommended, Values);
  }

  Future<void> Run({
    required void Function(String) Status,
    required Future<String> Function(String, String, String) Answer,
    required void Function() Ready,
  }) async {
    final Wire = await Peer.Open(Identity, PreferRelay: UseTls);
    _Link = Wire;
    Timer? Heartbeat;
    try {
      if (_Stopped) return;
      final Existing = Resume;
      final EffectiveWidth =
          ((CustomWidth ?? Quality.Width).clamp(320, 3840)) & ~1;
      final EffectiveHeight =
          ((CustomHeight ?? Quality.Height).clamp(180, 3840)) & ~1;
      final EffectiveFps = (TargetFps ?? Quality.Fps).clamp(15, 144);
      final Pixels = EffectiveWidth * EffectiveHeight;
      final BaseKbps = Pixels >= 3840 * 2160
          ? 34000
          : Pixels >= 2560 * 1440
          ? 22000
          : Pixels >= 2560 * 1080
          ? 18000
          : Pixels >= 1920 * 1080
          ? 15000
          : Pixels >= 1600 * 900
          ? 11000
          : Pixels >= 1280 * 720
          ? 7000
          : Quality.Kbps;
      final AutoKbps = EffectiveFps > 60
          ? (BaseKbps * 1.25).round().clamp(9000, 42000)
          : EffectiveFps <= 30
          ? (BaseKbps * 0.65).round().clamp(2000, 28000)
          : BaseKbps.clamp(2000, 36000);
      final EffectiveKbps = (CustomKbps != null && CustomKbps! > 0)
          ? CustomKbps!.clamp(2000, 500000)
          : AutoKbps;
      final UseExtended =
          VirtualDisplay ||
          NativeDirect ||
          EffectiveWidth > 1920 ||
          EffectiveHeight > 1080 ||
          CustomWidth != null ||
          CustomHeight != null ||
          (CustomKbps != null && CustomKbps! > 0);
      if (Wire.ViaRelay && Peer.Relay != null) {
        _Turn = await TurnRoute.Open(
          Peer.Relay!,
          Identity,
          UseTls ? DesktopRoute.TurnTls : DesktopRoute.TurnUdp,
        );
      }
      if (_Stopped) return;
      final RouteCode = _Turn?.Kind.Code ?? 0;
      final HeaderSize = UseExtended ? 14 : 12;
      final Body = Uint8List(HeaderSize + (Existing?.length ?? 0));
      final Request = ByteData.sublistView(Body)
        ..setUint8(0, UseExtended ? RouteCode | 0x80 : RouteCode)
        ..setUint16(1, EffectiveWidth)
        ..setUint16(3, EffectiveHeight)
        ..setUint8(5, EffectiveFps)
        ..setUint16(HeaderSize - 4, 20);
      if (UseExtended) {
        final DirectFlag = (NativeDirect && !Wire.ViaRelay) ? 8 : 0;
        final HevcFlag = (PreferHevc && DirectFlag != 0) ? 16 : 0;
        final ExtendFlag = ExtendSecondScreen ? 32 : 0;
        final HdrFlag = (PreferHdr10 && PreferHevc && DirectFlag != 0) ? 64 : 0;
        final Flags =
            ((VirtualDisplay || ExtendSecondScreen) ? 2 : 0) |
            (AllowPhysicalFallback ? 4 : 0) |
            DirectFlag |
            HevcFlag |
            ExtendFlag |
            HdrFlag;
        Request.setUint32(6, EffectiveKbps);
        Body[12] = Flags;
      } else {
        Request.setUint16(6, EffectiveKbps);
      }
      if (Existing != null) {
        Body[HeaderSize - 1] = 1;
        Body.setAll(HeaderSize, Existing);
      }
      await Wire.Send(
        ViewOnly ? WireKind.MobileView : WireKind.MobileDesktop,
        Body,
      );
      var Reply = await Wire.Read(const Duration(seconds: 14));
      if (Reply.Kind == WireKind.Pending && Reply.Body.isEmpty) {
        Status('请在电脑上批准桌面访问。');
        Reply = await Wire.Read(const Duration(seconds: 50));
      }
      if (Reply.Kind != WireKind.Accepted ||
          Reply.Body.length < 40 ||
          Reply.Body.length != 40 + Reply.Body[39]) {
        throw const MobileIssue('主机未接受移动桌面连接，请核对两端版本。');
      }
      final Profile = ByteData.sublistView(Reply.Body);
      final Width = Profile.getUint16(0), Height = Profile.getUint16(2);
      final NegotiatedFps = Reply.Body[4];
      if (Width < 2 || Height < 2 || NegotiatedFps == 0) {
        throw const MobileIssue('主机返回的视频规格无效。');
      }
      Resume = Uint8List.fromList(Reply.Body.sublist(7, 39));
      Status('已协商 H.264 · $Width × $Height · ${NegotiatedFps}fps');
      final Offer = await Wire.Read(const Duration(seconds: 14));
      if (Offer.Kind != WireKind.Offer) throw const MobileIssue('未收到主机视频描述。');
      final Response = await Answer(
        utf8.decode(Offer.Body),
        _Turn?.RelayAddress ?? Peer.Address,
        Wire.LocalAddress,
      );
      if (_Stopped) return;
      await Wire.Send(WireKind.Answer, utf8.encode(Response));
      bool First = true;
      while (!_Stopped) {
        final PrivacyBits = _PendingPrivacyBits;
        if (PrivacyBits != null) {
          _PendingPrivacyBits = null;
          await Wire.Send(WireKind.PrivacyControl, [PrivacyBits]);
          final PrivacyAck = await Wire.Read(const Duration(seconds: 6));
          if (PrivacyAck.Kind == WireKind.PrivacyReply &&
              PrivacyAck.Body.length >= 2) {
            OnPrivacyReply?.call(
              PrivacyAck.Body[0] == 1,
              PrivacyAck.Body[1] == 1,
            );
          }
        }
        if (_Stopped) break;
        final DisplayTarget = _PendingSelectDisplay;
        if (DisplayTarget != null) {
          _PendingSelectDisplay = null;
          await Wire.Send(WireKind.SelectDisplay, [
            (DisplayTarget >> 8) & 0xFF,
            DisplayTarget & 0xFF,
          ]);
        }
        if (_Stopped) break;
        final ScaleTarget = _PendingScaleSet;
        if (ScaleTarget != null || _PendingScaleQuery) {
          _PendingScaleSet = null;
          _PendingScaleQuery = false;
          if (ScaleTarget == null) {
            await Wire.Send(WireKind.ScreenScaleGet);
          } else {
            await Wire.Send(WireKind.ScreenScaleSet, [
              ScaleTarget >> 8,
              ScaleTarget & 0xFF,
            ]);
          }
          final ScaleAck = await Wire.Read(const Duration(seconds: 6));
          if (ScaleAck.Kind == WireKind.ScreenScaleReply) {
            _ParseAndEmitScaleReply(ScaleAck.Body);
          }
        }
        if (!_Stopped && Heartbeat == null) {
          await Wire.Send(WireKind.Ping);
          final Pong = await Wire.Read(const Duration(seconds: 15));
          if (Pong.Kind == WireKind.Close) {
            Resume = null;
            throw const MobileIssue('被控端已结束桌面会话。');
          }
          if (Pong.Kind != WireKind.Pong || Pong.Body.length != 16) {
            throw const MobileIssue('桌面心跳不兼容。');
          }
          Heartbeat = Timer(const Duration(milliseconds: 550), () {
            Heartbeat = null;
            _Wake();
          });
          if (First) {
            First = false;
            Ready();
          }
        }
        // 同一 isolate 中检查待发项并进入等待。回调在读回复期间产生的新命令也必须处理。
        if (!_Stopped &&
            _PendingPrivacyBits == null &&
            _PendingSelectDisplay == null &&
            _PendingScaleSet == null &&
            !_PendingScaleQuery) {
          _Idle = Completer<void>();
          await _Idle!.future;
        }
      }
    } finally {
      Heartbeat?.cancel();
      _Idle = null;
      Wire.Close();
      _Turn?.Close();
    }
  }

  void Close() {
    _Stopped = true;
    _Wake();
    _Link?.Close();
    _Turn?.Close();
  }
}
