import 'dart:async';
import 'dart:io';
import 'dart:typed_data';

import 'package:async/async.dart';
import 'package:crypto/crypto.dart';

class MobileIssue implements Exception {
  const MobileIssue(this.Message);
  final String Message;
  @override
  String toString() => Message;
}

class LinkLost extends MobileIssue {
  const LinkLost(super.Message);
}

class PeerRejected extends MobileIssue {
  const PeerRejected(this.Code, String Message) : super(Message);
  final int Code;
}

typedef LanFrame = ({int Kind, Uint8List Body});

/// Wire values from LanRemote/Core/Protocol.hpp. New kinds are appended by the owning C++ protocol.
abstract final class WireKind {
  static const Pair = 1, Pending = 3, Reject = 4, Paired = 5, Accepted = 6;
  static const Offer = 7, Answer = 8, Ping = 12, Pong = 13, Close = 14;
  static const FileLink = 25, FilePoll = 26, FileOffer = 27, FileDecision = 28, FileChunk = 29, FileDone = 30;
  static const PairNamed = 31, ScreenScaleGet = 48, ScreenScaleSet = 49, ScreenScaleReply = 50;
  static const ToolCapabilities = 51, ToolCapabilitiesReply = 52, OpenFiles = 53;
  static const OpenTerminal = 54, TerminalReady = 55, TerminalPoll = 56, TerminalOutput = 57, TerminalEnd = 58;
  static const MobileDesktop = 59, MobileView = 60, OpenProjectTerminal = 61;
  static const ClipboardReply = 24, ToolRequest = 63;
  static const AccountLanAuth = 64, ClipboardPoll = 65, ClipboardMeta = 66, ClipboardAck = 67;
  static const ClipboardChunk = 68, ClipboardCommit = 69;
  static const PrivacyControl = 70, PrivacyReply = 71;
  static const PreviewSnapshotReq = 72, PreviewSnapshotData = 73;
  static const DevPreviewOpen = 74, DevPreviewData = 75, DevPreviewClose = 76;
  static const TerminalList = 77, TerminalListReply = 78;
  static const GameLibraryReq = 79, GameLibraryReply = 80;
  static const FileResumeOffer = 81;
  static const HostInfoReq = 82, HostInfoReply = 83;
  static const SelectDisplay = 84;
}

/// 跨版本扩展能力位（与 Core/Capabilities.hpp 保持逐位一致）。
abstract final class CapabilityBits {
  static const DesktopControl = 1 << 0;
  static const ViewOnly = 1 << 1;
  static const Files = 1 << 2;
  static const FileResume = 1 << 3;
  static const Terminal = 1 << 4;
  static const TerminalSpectator = 1 << 5;
  static const RichClipboard = 1 << 6;
  static const MultiDisplay = 1 << 7;
  static const VirtualDisplay = 1 << 8;
  static const PrivacyScreen = 1 << 9;
  static const WakeOnLan = 1 << 10;
  static const Gamepad = 1 << 11;
  static const GameLibrary = 1 << 12;
  static const PreviewWall = 1 << 13;
  static const DevPreview = 1 << 14;
  static const AudioUplink = 1 << 15;
  static const TeamJobs = 1 << 16;
  static const SyncBroadcast = 1 << 17;

  static String HintForMissing(int Flag) => switch (Flag) {
    Terminal => '对端主机版本暂不支持交互终端，仍可进入已授权桌面。',
    FileResume => '对端主机暂不支持断点续传，已自动降级为整文件传输。',
    PrivacyScreen => '对端主机未启用隐私屏，请升级至 0.6.50+ 安装版服务。',
    Gamepad => '对端主机未启用虚拟手柄驱动，手柄输入暂不可用。',
    PreviewWall => '对端主机暂不支持屏幕墙低带宽预览。',
    DevPreview => '对端主机暂不支持限时开发服务预览。',
    TeamJobs => '对端主机未接入团队批量维护授权。',
    _ => '对端版本暂不支持该扩展能力，请升级两端后重试。',
  };
}

/// Matches the LR version-one envelope in Core/Protocol.hpp. Each link has one reader.
class LanLink {
  LanLink._(this._Socket, this.LocalAddress, this.ViaRelay)
      : _Reader = ChunkedStreamReader<int>(_Socket);
  final bool ViaRelay;
  final SecureSocket _Socket;
  final String LocalAddress;
  final ChunkedStreamReader<int> _Reader;
  bool _Closed = false;
  static const MaxBody = 48 * 1024;
  static const SetupWait = Duration(seconds: 8);

  static Future<LanLink> Open(
    String Host,
    int Port,
    String Fingerprint,
    SecurityContext Context,
  ) async {
    final Raw = await Socket.connect(Host, Port, timeout: SetupWait);
    try {
      Raw.setOption(SocketOption.tcpNoDelay, true);
      return await Secure(Raw, Host, Fingerprint, Context);
    } catch (_) {
      Raw.destroy();
      rethrow;
    }
  }

  static Future<String> _ResolveLocalIpv4(Socket Raw, String RemoteHost) async {
    final Remote = RemoteHost.startsWith('::ffff:')
        ? RemoteHost.substring(7)
        : RemoteHost;
    if (Remote == '127.0.0.1' || Remote == 'localhost') return '127.0.0.1';
    final RawAddr = Raw.address.address;
    final Candidate = RawAddr.startsWith('::ffff:')
        ? RawAddr.substring(7)
        : RawAddr;
    final RemoteBytes = InternetAddress.tryParse(Remote)?.rawAddress;
    final CandAddr = InternetAddress.tryParse(Candidate);
    if (CandAddr != null &&
        CandAddr.type == InternetAddressType.IPv4 &&
        Candidate != '0.0.0.0' &&
        Candidate != Remote) {
      return Candidate;
    }
    try {
      final Interfaces = await NetworkInterface.list(
        type: InternetAddressType.IPv4,
        includeLoopback: false,
      );
      String? Best;
      int BestScore = -1;
      for (final Iface in Interfaces) {
        for (final Addr in Iface.addresses) {
          if (Addr.type != InternetAddressType.IPv4 || Addr.isLoopback) continue;
          final Ip = Addr.address;
          if (Ip == '0.0.0.0' || Ip == Remote) continue;
          int Score = 0;
          if (RemoteBytes != null && RemoteBytes.length == 4 && Addr.rawAddress.length == 4) {
            for (int B = 0; B < 4; ++B) {
              final Diff = RemoteBytes[B] ^ Addr.rawAddress[B];
              if (Diff == 0) {
                Score += 8;
              } else {
                for (int Bit = 7; Bit >= 0; --Bit) {
                  if ((Diff & (1 << Bit)) == 0) {
                    Score++;
                  } else {
                    break;
                  }
                }
                break;
              }
            }
          }
          if (Score > BestScore) {
            BestScore = Score;
            Best = Ip;
          }
        }
      }
      if (Best != null) return Best;
    } catch (_) {}
    return Candidate;
  }

  static Future<LanLink> Secure(
    Socket Raw,
    String Host,
    String Fingerprint,
    SecurityContext Context, {bool ViaRelay = false}
  ) async {
    try {
      final Local = await _ResolveLocalIpv4(Raw, Host);
      return LanLink._(await Pinned(Raw, Host, Fingerprint, Context), Local, ViaRelay);
    } catch (_) {
      Raw.destroy();
      rethrow;
    }
  }

  static Future<SecureSocket> Pinned(
    Socket Raw,
    String Host,
    String Fingerprint,
    SecurityContext Context, {
    List<String>? Protocols,
  }) async {
    bool Matches(X509Certificate Cert) {
      final Now = DateTime.now();
      return Now.isAfter(Cert.startValidity) &&
          Now.isBefore(Cert.endValidity) &&
          sha256.convert(Cert.der).toString() == Fingerprint;
    }

    try {
      final Tls = await SecureSocket.secure(
        Raw,
        host: Host,
        context: Context,
        supportedProtocols: Protocols,
        onBadCertificate: Matches,
      ).timeout(SetupWait);
      final Peer = Tls.peerCertificate;
      if (Peer == null || !Matches(Peer)) {
        Tls.destroy();
        throw const MobileIssue('主机证书与已核验的指纹不符。请在被控端重新核对设备。');
      }
      return Tls;
    } catch (_) {
      Raw.destroy();
      rethrow;
    }
  }

  Future<void> Send(int Kind, [List<int> Body = const []]) async {
    if (Body.length > MaxBody) throw const MobileIssue('消息超出协议限制。');
    final Header = Uint8List.fromList([76, 82, 1, Kind, 0, 0, 0, 0]);
    ByteData.sublistView(Header).setUint32(4, Body.length);
    _Socket.add(Header);
    if (Body.isNotEmpty) _Socket.add(Body);
    await _Socket.flush().timeout(SetupWait);
  }

  Future<LanFrame> Read([Duration Deadline = SetupWait]) =>
      _ReadFrame().timeout(Deadline);

  Future<LanFrame> _ReadFrame() async {
    final Header = await _Reader.readBytes(8);
    if (Header.length != 8) throw const LinkLost('主机已关闭连接。');
    final Size = ByteData.sublistView(Header).getUint32(4);
    if (Header[0] != 76 ||
        Header[1] != 82 ||
        Header[2] != 1 ||
        Size > MaxBody) {
      throw const MobileIssue('主机返回了不兼容的协议消息。');
    }
    final Body = await _Reader.readBytes(Size);
    if (Body.length != Size) throw const LinkLost('消息接收中断。');
    if (Header[3] == WireKind.Reject) {
      final Reason = Body.length == 1 ? Body.first : 0;
      throw PeerRejected(Reason, switch (Reason) {
        1 => '主机已撤销信任，请重新配对。',
        2 => '添加码已失效，请在主机生成新码。',
        3 => '对方已拒绝本次请求。',
        4 => '主机正被其他设备控制，同一时间仅支持单个主控。',
        5 => '主机会话、用户桌面或项目目录当前不可用。',
        6 => '主机版本不支持本次请求，请核对接收端版本。',
        7 => '主机当前显示器不支持请求的分辨率或刷新率。',
        8 => '主机编码器不支持当前视频格式。',
        9 => '主机尚未安装或未启用 SudoVDA 虚拟屏幕驱动。',
        _ => '主机未接受本次请求。',
      });
    }
    return (Kind: Header[3], Body: Body);
  }

  void Close() {
    if (_Closed) return;
    _Closed = true;
    _Socket.destroy();
    unawaited(_Reader.cancel());
  }
}
