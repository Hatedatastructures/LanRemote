import 'dart:async';
import 'dart:convert';
import 'dart:io';

import 'package:file_selector_platform_interface/file_selector_platform_interface.dart';
import 'package:flutter/services.dart';

import 'device_identity.dart';
import 'lan_link.dart';
import 'mobile_pairing.dart';

class Inbox {
  static const Documents = MethodChannel('lanremote/documents');
  static Future<Directory> ForPeer(String Fingerprint) async {
    if (!RegExp(r'^[a-f0-9]{64}$').hasMatch(Fingerprint))
      throw const MobileIssue('设备指纹无效。');
    final Root = await Documents.invokeMethod<String>('inbox');
    if (Root == null || Root.isEmpty) throw const MobileIssue('无法访问收件箱。');
    return Directory('$Root/$Fingerprint').create(recursive: true);
  }

  static Future<List<File>> ListReceived(Directory Root) async {
    final Files = <File>[];
    await for (final Entry in Root.list(followLinks: false)) {
      if (Entry is Directory &&
          Entry.uri.pathSegments
              .where((Part) => Part.isNotEmpty)
              .last
              .startsWith('received-')) {
        await for (final Child in Entry.list(followLinks: false)) {
          if (Child is File) Files.add(Child);
        }
      }
    }
    return Files;
  }

  static Future<bool> Export(File Source) async =>
      await Documents.invokeMethod<bool>('export', {'path': Source.path}) ??
      false;
}

typedef FileOffer = Future<bool> Function(String Name, int Size);

class MobileFiles {
  MobileFiles(
    this._Peer,
    this._Identity,
    this._Inbox,
    this._Accept,
    this._Report,
    this._Received,
  );
  final PairedDevice _Peer;
  final DeviceIdentity _Identity;
  final Directory _Inbox;
  final FileOffer _Accept;
  final void Function(String) _Report;
  final void Function(File) _Received;
  LanLink? _Link;
  XFile? _Queued;
  bool _Closed = false;
  bool Busy = false;
  void Function()? OnConnected;
  void Function()? OnIdle;
  Future<void> Function(String Name, int Size)? OnIncoming;
  Future<void> Function(int Count)? OnProgress;
  Future<void> Function(bool Accepted)? OnFinished;
  Completer<void>? _Paused;

  void SetPaused(bool Pause) {
    if (Pause) {
      _Paused ??= Completer<void>();
    } else {
      _Paused?.complete();
      _Paused = null;
    }
  }

  Future<void> _CheckPaused() async {
    while (_Paused != null) {
      await _Paused!.future;
    }
    if (_Closed) throw const MobileIssue('文件会话已关闭。');
  }

  bool Ready = false;
  Completer<void>? _Wake;

  void Queue(XFile Source) {
    if (!Ready || Busy || _Queued != null || _Closed)
      throw const MobileIssue('当前文件操作尚未结束。');
    _Queued = Source;
    Busy = true;
    _Report('等待发送 ${Source.name}');
    _Wake?.complete();
    _Wake = null;
  }

  Future<void> Run() async {
    final Link = await _Peer.Open(_Identity);
    _Link = Link;
    try {
      if (_Closed) return;
      await Link.Send(
        WireKind.OpenFiles,
      ); // OpenFiles on the authenticated control port.
      var Reply = await Link.Read();
      if (Reply.Kind == WireKind.Pending && Reply.Body.isEmpty) {
        _Report('请在电脑上批准本次文件会话。');
        Reply = await Link.Read(const Duration(seconds: 90));
      }
      if (Reply.Kind != WireKind.FileLink || Reply.Body.isNotEmpty)
        throw const MobileIssue('主机不支持独立文件会话。');
      if (_Closed) return;
      Ready = true;
      OnConnected?.call();
      _Report('文件会话已连接');
      while (!_Closed) {
        if (!Busy) OnIdle?.call();
        final Outgoing = _Queued;
        _Queued = null;
        if (Outgoing != null) {
          final Accepted = await _Send(Link, Outgoing);
          await OnFinished?.call(Accepted);
          Busy = false;
          _Report(_TransferResult);
        } else {
          await Link.Send(WireKind.FilePoll);
          final Offer = await Link.Read();
          if (Offer.Kind == WireKind.FileOffer) {
            Busy = true;
            await _Receive(Link, Offer.Body);
            Busy = _Queued != null;
            _Report(_TransferResult);
          } else if (Offer.Kind != WireKind.FilePoll || Offer.Body.isNotEmpty) {
            throw const MobileIssue('文件会话收到意外消息。');
          }
        }
        if (_Queued == null && !_Closed) {
          final Wake = _Wake = Completer<void>();
          await Wake.future.timeout(
            const Duration(seconds: 2),
            onTimeout: () {},
          );
          _Wake = null;
        }
      }
    } finally {
      Close();
    }
  }

  String _TransferResult = '';
  static const _Chunk = 32 * 1024;
  static bool _ValidName(String Name) =>
      Name.trim().isNotEmpty &&
      Name.length <= 255 &&
      Name == Name.trim() &&
      !Name.endsWith('.') &&
      !RegExp(
        r'[<>:"/\\|?*\x00-\x1f\x7f-\x9f\u2028-\u202e\u2066-\u2069]',
      ).hasMatch(Name);

  Future<bool> _Send(LanLink Link, XFile Source) async {
    if (!_ValidName(Source.name)) throw const MobileIssue('文件名含有主机不支持的字符。');
    final Size = await Source.length();
    final Length = ByteData(8)..setUint64(0, Size);
    await Link.Send(WireKind.FileOffer, [
      ...Length.buffer.asUint8List(),
      ...utf8.encode(Source.name),
    ]);
    _Report('等待对方接收 ${Source.name}');
    final Reply = await Link.Read(const Duration(seconds: 80));
    if (Reply.Kind != WireKind.FileDecision ||
        Reply.Body.length != 1 ||
        Reply.Body.first > 1)
      throw const MobileIssue('文件接收响应无效。');
    if (Reply.Body.first == 0) {
      _TransferResult = '对方已拒收 ${Source.name}';
      return false;
    }
    int Sent = 0;
    var Last = -1;
    await for (final Bytes in Source.openRead()) {
      if (Bytes.length > Size - Sent) throw const MobileIssue('源文件大小已改变。');
      for (int I = 0; I < Bytes.length; I += _Chunk) {
        if (_Paused != null || _Closed) await _CheckPaused();
        final End = (I + _Chunk).clamp(0, Bytes.length);
        await Link.Send(WireKind.FileChunk, Bytes.sublist(I, End));
        Sent += End - I;
      }
      final Percent = Size > 0 ? Sent * 100 ~/ Size : 100;
      if (Last != Percent) {
        Last = Percent;
        await OnProgress?.call(Sent);
        _Report('发送 ${Source.name} · $Percent%');
      }
    }
    if (Sent != Size) throw const MobileIssue('文件读取提前结束。');
    final Receipt = await Link.Read();
    if (Receipt.Kind != WireKind.FileDone || Receipt.Body.isNotEmpty)
      throw const MobileIssue('未收到保存回执。');
    _TransferResult = '已发送 ${Source.name}';
    return true;
  }

  Future<void> _Receive(LanLink Link, Uint8List Offer) async {
    if (Offer.length < 9 || Offer.length > 1028)
      throw const MobileIssue('无效的文件请求。');
    final Size = ByteData.sublistView(Offer).getUint64(0);
    final Name = utf8.decode(Offer.sublist(8));
    if (Size < 0 || !_ValidName(Name)) throw const MobileIssue('文件名或大小无效。');
    if (!await _Accept(Name, Size)) {
      await Link.Send(WireKind.FileDecision, [0]);
      _TransferResult = '已拒收 $Name';
      return;
    }
    await OnIncoming?.call(Name, Size);
    final Partial = await _Inbox.createTemp('.partial-');
    try {
      final Target = File('${Partial.path}/$Name');
      final Output = await Target.open(mode: FileMode.write);
      try {
        await Link.Send(WireKind.FileDecision, [1]);
        var Count = 0, Last = -1;
        while (Count < Size) {
          if (_Paused != null || _Closed) await _CheckPaused();
          final Part = await Link.Read();
          if (Part.Kind != WireKind.FileChunk ||
              Part.Body.isEmpty ||
              Part.Body.length > _Chunk ||
              Part.Body.length > Size - Count) {
            throw const MobileIssue('文件数据不完整。');
          }
          await Output.writeFrom(Part.Body);
          Count += Part.Body.length;
          final Percent = Count * 100 ~/ Size;
          if (Last != Percent) {
            Last = Percent;
            await OnProgress?.call(Count);
            _Report('接收 $Name · $Percent%');
          }
        }
        await Output.flush();
      } finally {
        await Output.close();
      }
      final Id = Partial.uri.pathSegments
          .where((Part) => Part.isNotEmpty)
          .last
          .substring('.partial-'.length);
      final Saved = await Partial.rename('${_Inbox.path}/received-$Id');
      _Received(File('${Saved.path}/$Name'));
      await Link.Send(WireKind.FileDone);
      await OnFinished?.call(true);
      _TransferResult = '已存入收件箱：$Name';
    } finally {
      if (await Partial.exists()) await Partial.delete(recursive: true);
    }
  }

  void Close() {
    _Closed = true;
    SetPaused(false);
    Ready = false;
    Busy = false;
    _Wake?.complete();
    _Wake = null;
    _Link?.Close();
    _Link = null;
  }
}
