import 'dart:async';
import 'dart:collection';
import 'dart:convert';
import 'dart:typed_data';

import 'device_identity.dart';
import 'lan_link.dart';
import 'mobile_pairing.dart';

class TerminalBookmark {
  const TerminalBookmark(this.Pid, this.Token, [this.Shell = '终端']);
  final int Pid;
  final String Token, Shell;
  Map<String, Object> ToJson() => {'pid': Pid, 'token': Token, 'shell': Shell};

  static TerminalBookmark FromJson(Map<String, dynamic> Row) {
    final Pid = Row['pid'], Token = Row['token'];
    if (Pid is! int ||
        Pid <= 0 ||
        Token is! String ||
        base64.decode(Token).length != 32) {
      throw const MobileIssue('保存的终端信息无效。');
    }
    return TerminalBookmark(Pid, Token, Row['shell'] as String? ?? '终端');
  }
}

/// 主机托管终端目录条目（覆盖 T09 跨端接管与只读旁观）。
class HostTerminalEntry {
  const HostTerminalEntry({
    required this.Id,
    required this.Pid,
    required this.PeerName,
    required this.Attached,
    required this.ShellName,
    required this.DirectoryLabel,
    required this.LastActivityEpochSec,
    required this.SpectatorCount,
    this.LastExitCode,
    required this.TokenHex,
  });

  final int Id;
  final int Pid;
  final String PeerName;
  final bool Attached;
  final String ShellName;
  final String DirectoryLabel;
  final int LastActivityEpochSec;
  final int SpectatorCount;
  final int? LastExitCode;
  final String TokenHex;

  TerminalBookmark ToBookmark() {
    final Bytes = Uint8List(32);
    for (var I = 0; I < 32 && (I * 2 + 1) < TokenHex.length; ++I) {
      Bytes[I] = int.parse(TokenHex.substring(I * 2, I * 2 + 2), radix: 16);
    }
    return TerminalBookmark(
      Pid,
      base64.encode(Bytes),
      ShellName.isEmpty ? '终端' : ShellName,
    );
  }

  static List<HostTerminalEntry> ParseInventory(List<int> Bytes) {
    final Text = utf8.decode(Bytes, allowMalformed: true);
    final Result = <HostTerminalEntry>[];
    for (final Line in Text.split('\n')) {
      final Trimmed = Line.trim();
      if (Trimmed.isEmpty) continue;
      final Parts = Trimmed.split('\t');
      if (Parts.length < 10) continue;
      Result.add(
        HostTerminalEntry(
          Id: int.tryParse(Parts[0]) ?? 0,
          Pid: int.tryParse(Parts[1]) ?? 0,
          PeerName: Parts[2],
          Attached: Parts[3] == '1',
          ShellName: Parts[4],
          DirectoryLabel: Parts[5],
          LastActivityEpochSec: int.tryParse(Parts[6]) ?? 0,
          SpectatorCount: int.tryParse(Parts[7]) ?? 0,
          LastExitCode: Parts[8].isEmpty ? null : int.tryParse(Parts[8]),
          TokenHex: Parts[9],
        ),
      );
    }
    return Result;
  }
}

/// 查询主机当前可接管/旁观的托管终端列表。
Future<List<HostTerminalEntry>> FetchHostTerminals(
  PairedDevice Peer,
  DeviceIdentity Identity,
) async {
  LanLink? Link;
  try {
    Link = await Peer.Open(Identity);
    await Link.Send(WireKind.TerminalList);
    final Reply = await Link.Read(const Duration(seconds: 5));
    if (Reply.Kind != WireKind.TerminalListReply) return const [];
    return HostTerminalEntry.ParseInventory(Reply.Body);
  } catch (_) {
    return const [];
  } finally {
    Link?.Close();
  }
}

/// 从终端输出流解析真实 OSC 133;D 命令完成退出码（免疫普通 stdout 文本伪造，覆盖 T05/T06）。
int? ParseOsc133ExitCode(Uint8List Chunk) {
  const Prefix = [0x1b, 0x5d, 0x31, 0x33, 0x33, 0x3b, 0x44]; // ESC ] 133 ; D
  if (Chunk.length <= Prefix.length) return null;
  int? LastCode;
  for (var I = 0; I + Prefix.length < Chunk.length; ++I) {
    var Matched = true;
    for (var K = 0; K < Prefix.length; ++K) {
      if (Chunk[I + K] != Prefix[K]) {
        Matched = false;
        break;
      }
    }
    if (!Matched) continue;
    var Pos = I + Prefix.length;
    var Code = 0;
    var HasDigits = false;
    var Negative = false;
    if (Pos < Chunk.length && Chunk[Pos] == 0x3b) {
      ++Pos;
      if (Pos < Chunk.length && Chunk[Pos] == 0x2d) {
        Negative = true;
        ++Pos;
      }
      while (Pos < Chunk.length && Chunk[Pos] >= 0x30 && Chunk[Pos] <= 0x39) {
        HasDigits = true;
        Code = Code * 10 + (Chunk[Pos] - 0x30);
        ++Pos;
      }
    }
    final BelTerm = Pos < Chunk.length && Chunk[Pos] == 0x07;
    final StTerm =
        Pos + 1 < Chunk.length && Chunk[Pos] == 0x1b && Chunk[Pos + 1] == 0x5c;
    if (BelTerm || StTerm) {
      LastCode = HasDigits ? (Negative ? -Code : Code) : 0;
      I = Pos;
    }
  }
  return LastCode;
}

/// A single writer with no retry of unacknowledged input. Each new link replays output from its own cursor.
class TerminalClient {
  TerminalClient(this.Peer, this.Identity);
  final PairedDevice Peer;
  final DeviceIdentity Identity;
  LanLink? _Link;
  bool _Closed = false, _End = false;
  bool Ready = false;
  int Columns = 80, Rows = 24;
  final _Input = Queue<Uint8List>();
  int _PendingBytes = 0;
  Completer<void>? _Wake;

  void _Notify() {
    _Wake?.complete();
    _Wake = null;
  }

  void Input(String Value) {
    if (!Ready || _Closed || _End || Value.isEmpty) return;
    final Bytes = utf8.encode(Value);
    if (_PendingBytes + Bytes.length > 65536)
      throw const MobileIssue('待发送输入超过限额，请分段粘贴。');
    _Input.addLast(Bytes);
    _PendingBytes += Bytes.length;
    _Notify();
  }

  void Resize(int Width, int Height) {
    Columns = Width.clamp(1, 600);
    Rows = Height.clamp(1, 300);
    _Notify();
  }

  void End() {
    _End = true;
    _Input.clear();
    _PendingBytes = 0;
    _Notify();
  }

  void Detach() {
    _Closed = true;
    Ready = false;
    _Input.clear();
    _PendingBytes = 0;
    _Notify();
    _Link?.Close();
  }

  Future<bool> Run({
    TerminalBookmark? Resume,
    String? Directory,
    bool ReadOnlySpectator = false,
    bool TakeoverWriter = false,
    required void Function(String) Status,
    required Future<void> Function(TerminalBookmark) Opened,
    required Future<void> Function(Uint8List, bool) Output,
  }) async {
    final Wire = await Peer.Open(Identity);
    _Link = Wire;
    try {
      if (_Closed) return false;
      final Grid = ByteData(4)
        ..setUint16(0, Columns)
        ..setUint16(2, Rows);
      final Path = Resume == null && Directory != null
          ? utf8.encode(Directory)
          : null;
      if (Path != null && (Path.isEmpty || Path.length > 1024))
        throw const MobileIssue('项目目录过长或为空。');
      await Wire.Send(
        Path == null ? WireKind.OpenTerminal : WireKind.OpenProjectTerminal,
        [
          ...Grid.buffer.asUint8List(),
          if (Resume != null) ...base64.decode(Resume.Token),
          if (Resume != null && (ReadOnlySpectator || TakeoverWriter))
            ReadOnlySpectator ? 1 : 2,
          if (Path != null) ...Path,
        ],
      );
      var Reply = await Wire.Read();
      if (Reply.Kind == WireKind.Pending && Reply.Body.isEmpty) {
        Status('请在主机上批准普通用户终端访问。');
        Reply = await Wire.Read(const Duration(seconds: 90));
      }
      if (Reply.Kind != WireKind.TerminalReady ||
          Reply.Body.length < 44 ||
          Reply.Body.length > 140)
        throw const MobileIssue('主机未提供这个终端。');
      final ReplayUntil = ByteData.sublistView(Reply.Body).getUint64(36);
      final Bookmark = TerminalBookmark(
        ByteData.sublistView(Reply.Body).getUint32(32),
        base64.encode(Reply.Body.sublist(0, 32)),
        Reply.Body.length == 44 ? '终端' : utf8.decode(Reply.Body.sublist(44)),
      );
      await Opened(Bookmark);
      var Offset = 0;
      while (!_Closed) {
        if (!Ready && Offset >= ReplayUntil) {
          Ready = true;
          Status('${Bookmark.Shell} · PID ${Bookmark.Pid}');
        }
        if (_End) {
          await Wire.Send(WireKind.TerminalEnd);
          final Ack = await Wire.Read();
          if (Ack.Kind != WireKind.TerminalEnd || Ack.Body.isNotEmpty)
            throw const MobileIssue('终端结束尚未确认。');
          return true;
        }
        final Count = _PendingBytes.clamp(0, 4096);
        final Width = Columns, Height = Rows;
        final Batch = Uint8List(12 + Count);
        ByteData.sublistView(Batch)
          ..setUint64(0, Offset)
          ..setUint16(8, Width)
          ..setUint16(10, Height);
        for (var Pos = 12; Pos < Batch.length;) {
          final Chunk = _Input.removeFirst();
          final Take = Chunk.length.clamp(0, Batch.length - Pos);
          Batch.setRange(Pos, Pos + Take, Chunk);
          if (Take < Chunk.length)
            _Input.addFirst(Uint8List.sublistView(Chunk, Take));
          Pos += Take;
        }
        _PendingBytes -= Count;
        await Wire.Send(WireKind.TerminalPoll, Batch);
        final Frame = await Wire.Read();
        if (Frame.Kind != WireKind.TerminalOutput ||
            Frame.Body.length < 9 ||
            Frame.Body[8] > 1) {
          throw const MobileIssue('终端输出格式不兼容。');
        }
        final Start = ByteData.sublistView(Frame.Body).getUint64(0);
        if (Start < Offset) throw const MobileIssue('终端输出顺序无效。');
        final Bytes = Uint8List.sublistView(Frame.Body, 9);
        if (!_Closed && (Bytes.isNotEmpty || Start != Offset))
          await Output(Bytes, Start != Offset);
        if (Frame.Body[8] == 1) return true;
        final Progress = Start != Offset || Bytes.isNotEmpty;
        Offset = Start + Bytes.length;
        // 重放仍有进展时连续拉取。空轮询保持原退避，读取期间的尺寸变化立即提交。
        if (!_Closed &&
            !_End &&
            _Input.isEmpty &&
            Width == Columns &&
            Height == Rows &&
            (Ready || !Progress) &&
            Bytes.length < 32768) {
          final Wake = _Wake = Completer<void>();
          await Wake.future.timeout(
            const Duration(milliseconds: 40),
            onTimeout: () {},
          );
          _Wake = null;
        }
      }
      return false;
    } finally {
      Detach();
    }
  }
}
