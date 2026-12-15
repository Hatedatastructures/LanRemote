import 'coloros_style.dart';
import 'dart:convert';

import 'package:flutter/services.dart';
import 'package:material_ui/material_ui.dart';

import 'add_device.dart';
import 'device_identity.dart';
import 'lan_link.dart';
import 'mobile_pairing.dart';

class ClipboardTransfer {
  LanLink? _Link;
  bool _Closed = false;
  void Close() {
    _Closed = true;
    _Link?.Close();
  }

  Future<String?> Exchange(
    PairedDevice Peer,
    DeviceIdentity Identity,
    String? Text,
    void Function(String) Status,
  ) async {
    final Payload = Text == null ? <int>[] : utf8.encode(Text);
    if (Text != null && Payload.isEmpty) throw const MobileIssue('本机剪贴板没有文字。');
    if (Payload.length > 16384)
      throw const MobileIssue('文本超过 16 KiB，请通过文件入口发送。');
    final Wire = await Peer.Open(Identity);
    _Link = Wire;
    try {
      if (_Closed) throw const MobileIssue('已取消本次传递。');
      await Wire.Send(WireKind.ToolRequest, [Text == null ? 1 : 2, ...Payload]);
      var Reply = await Wire.Read();
      if (Reply.Kind == WireKind.Pending && Reply.Body.isEmpty) {
        Status('等待对方批准本次传递…');
        Reply = await Wire.Read(const Duration(seconds: 45));
      }
      if (Reply.Kind != WireKind.ClipboardReply ||
          Reply.Body.isEmpty ||
          Reply.Body.length > 16385)
        throw const MobileIssue('剪贴板响应不兼容。');
      switch (Reply.Body.first) {
        case 0:
          return Text == null ? utf8.decode(Reply.Body.sublist(1)) : null;
        case 1:
          throw const MobileIssue('对方已拒绝本次剪贴板传递。');
        case 2:
          throw const MobileIssue('主机剪贴板没有文字，请用文件入口传输图片。');
        case 3:
          throw const MobileIssue('主机文本超限，请使用文件入口。');
        default:
          throw const MobileIssue('主机剪贴板暂时不可用。');
      }
    } finally {
      Close();
    }
  }
}

class MobileClipboardPage extends StatefulWidget {
  const MobileClipboardPage(
    this.Peer,
    this.Identity, {
    this.OnConnected,
    super.key,
  });
  final VoidCallback? OnConnected;
  final PairedDevice Peer;
  final DeviceIdentity Identity;
  @override
  State<MobileClipboardPage> createState() => _MobileClipboardPageState();
}

class _MobileClipboardPageState extends State<MobileClipboardPage>
    with WidgetsBindingObserver {
  ClipboardTransfer? _Operation;
  String _Status = '';
  @override
  void initState() {
    super.initState();
    WidgetsBinding.instance.addObserver(this);
  }

  void _Report(String Value) {
    if (mounted) setState(() => _Status = Value);
  }

  Future<void> _Run(bool Read) async {
    if (_Operation != null) return;
    final Operation = ClipboardTransfer();
    setState(() {
      _Operation = Operation;
      _Status = '正在核验主机…';
    });
    try {
      final Local = Read
          ? null
          : (await Clipboard.getData(Clipboard.kTextPlain))?.text ?? '';
      if (!mounted || _Operation != Operation) return;
      final Incoming = await Operation.Exchange(
        widget.Peer,
        widget.Identity,
        Local,
        _Report,
      );
      if (mounted) widget.OnConnected?.call();
      if (!mounted || _Operation != Operation) return;
      if (Incoming != null) {
        final Allow = await showDialog<bool>(
          context: context,
          builder: (C) => AlertDialog(
            title: Text('复制来自 ${widget.Peer.Name} 的文字？'),
            content: SingleChildScrollView(child: SelectableText(Incoming)),
            actions: [
              TextButton(
                onPressed: () => Navigator.pop(C, false),
                child: const Text('取消'),
              ),
              FilledButton(
                onPressed: () => Navigator.pop(C, true),
                child: const Text('复制到本机'),
              ),
            ],
          ),
        );
        if (Allow != true || !mounted || _Operation != Operation) {
          _Report('已取消复制。');
          return;
        }
        await Clipboard.setData(ClipboardData(text: Incoming));
      }
      _Report(Read ? '已复制到本机。' : '文字已发送。');
    } catch (Error) {
      if (identical(_Operation, Operation)) _Report(ConnectionMessage(Error));
    } finally {
      Operation.Close();
      if (mounted && identical(_Operation, Operation))
        setState(() => _Operation = null);
    }
  }

  @override
  void didChangeAppLifecycleState(AppLifecycleState State) {
    if (State == AppLifecycleState.paused) {
      _Operation?.Close();
      _Operation = null;
      _Report('本次传递已取消。');
    }
  }

  @override
  void dispose() {
    WidgetsBinding.instance.removeObserver(this);
    _Operation?.Close();
    super.dispose();
  }

  @override
  Widget build(BuildContext Context) => Scaffold(
    appBar: AppBar(title: Text('${widget.Peer.Name} · 剪贴板')),
    body: MobileContent(
      child: ListView(
        padding: const EdgeInsets.all(16),
        children: [
          FilledButton(
            onPressed: _Operation == null ? () => _Run(false) : null,
            child: const Text('发送本机剪贴板文字'),
          ),
          OutlinedButton(
            onPressed: _Operation == null ? () => _Run(true) : null,
            child: const Text('取回主机剪贴板文字'),
          ),
          if (_Status.isNotEmpty)
            Semantics(liveRegion: true, child: Text(_Status)),
        ],
      ),
    ),
  );
}
