import 'coloros_style.dart';
import 'dart:async';
import 'dart:convert';
import 'dart:typed_data';

import 'package:material_ui/material_ui.dart';

import 'add_device.dart';
import 'device_identity.dart';
import 'lan_link.dart';
import 'mobile_pairing.dart';

/// 受限开发服务预览租约（覆盖 T08：单端口回环、明确 TTL、主机随时可撤销）。
class DevPreviewLeaseInfo {
  const DevPreviewLeaseInfo({
    required this.LeaseId,
    required this.Port,
    required this.RemainingSeconds,
    required this.ProjectLabel,
    required this.OpenedAtMs,
  });

  final String LeaseId;
  final int Port;
  final int RemainingSeconds;
  final String ProjectLabel;
  final int OpenedAtMs;

  int SecondsLeft(DateTime Now) {
    final Elapsed = (Now.millisecondsSinceEpoch - OpenedAtMs) ~/ 1000;
    return (RemainingSeconds - Elapsed).clamp(0, RemainingSeconds);
  }

  static DevPreviewLeaseInfo? ParseReply(Uint8List Body) {
    final Text = utf8.decode(Body, allowMalformed: true).trim();
    final Parts = Text.split('\t');
    if (Parts.length < 4) return null;
    final Port = int.tryParse(Parts[1]) ?? 0;
    final Remaining = int.tryParse(Parts[2]) ?? 0;
    if (Parts[0].isEmpty || Port < 1024 || Port > 65535) return null;
    return DevPreviewLeaseInfo(
      LeaseId: Parts[0],
      Port: Port,
      RemainingSeconds: Remaining,
      ProjectLabel: Parts.sublist(3).join('\t'),
      OpenedAtMs: DateTime.now().millisecondsSinceEpoch,
    );
  }
}

/// 限时开发服务预览页：仅允许主机回环高位端口（>=1024），带倒计时与一键撤销。
class DevPreviewPage extends StatefulWidget {
  const DevPreviewPage(
    this.Peer,
    this.Identity, {
    super.key,
    this.OnConnected,
    this.DefaultLabel = '',
  });

  final VoidCallback? OnConnected;
  final PairedDevice Peer;
  final DeviceIdentity Identity;
  final String DefaultLabel;

  @override
  State<DevPreviewPage> createState() => _DevPreviewPageState();
}

class _DevPreviewPageState extends State<DevPreviewPage> {
  final _PortInput = TextEditingController(text: '3000');
  final _LabelInput = TextEditingController();
  int _TtlMinutes = 15;
  bool _Busy = false;
  String _Status = '仅转发主机本机回环开发端口（127.0.0.1），租约到期自动失效。';
  DevPreviewLeaseInfo? _Lease;
  Timer? _Countdown;

  @override
  void initState() {
    super.initState();
    _LabelInput.text = widget.DefaultLabel.isEmpty
        ? '开发服务'
        : widget.DefaultLabel;
  }

  @override
  void dispose() {
    _Countdown?.cancel();
    _PortInput.dispose();
    _LabelInput.dispose();
    super.dispose();
  }

  Future<void> _OpenLease() async {
    final Port = int.tryParse(_PortInput.text.trim()) ?? 0;
    if (Port < 1024 || Port > 65535) {
      setState(() => _Status = '请输入 1024-65535 之间的本机开发端口，禁止访问特权端口。');
      return;
    }
    setState(() {
      _Busy = true;
      _Status = '正在向 ${widget.Peer.Name} 申请限时回环预览租约…';
    });
    LanLink? Link;
    try {
      Link = await widget.Peer.Open(widget.Identity);
      final LabelBytes = utf8.encode(_LabelInput.text.trim());
      final TtlSec = _TtlMinutes * 60;
      final Body = Uint8List(4 + LabelBytes.length);
      Body[0] = (Port >> 8) & 0xff;
      Body[1] = Port & 0xff;
      Body[2] = (TtlSec >> 8) & 0xff;
      Body[3] = TtlSec & 0xff;
      Body.setRange(4, Body.length, LabelBytes);
      await Link.Send(WireKind.DevPreviewOpen, Body);
      final Reply = await Link.Read();
      if (Reply.Kind != WireKind.DevPreviewData) {
        throw const MobileIssue('主机暂未开启受限开发服务预览。');
      }
      final Parsed = DevPreviewLeaseInfo.ParseReply(Reply.Body);
      if (Parsed == null) throw const MobileIssue('主机返回的预览租约格式无效。');
      if (!mounted) return;
      widget.OnConnected?.call();
      _Countdown?.cancel();
      _Countdown = Timer.periodic(const Duration(seconds: 1), (_) {
        if (!mounted || _Lease == null) {
          _Countdown?.cancel();
          _Countdown = null;
          return;
        }
        if (_Lease!.SecondsLeft(DateTime.now()) <= 0) {
          _Countdown?.cancel();
          _Countdown = null;
          setState(() {
            _Lease = null;
            _Status = '预览租约已到期并自动回收。';
          });
        } else {
          setState(() {});
        }
      });
      setState(() {
        _Lease = Parsed;
        _Status = '已获得限时回环预览租约：http://127.0.0.1:${Parsed.Port}';
      });
    } catch (Error) {
      if (mounted) setState(() => _Status = ConnectionMessage(Error));
    } finally {
      Link?.Close();
      if (mounted) setState(() => _Busy = false);
    }
  }

  Future<void> _RevokeLease() async {
    final Active = _Lease;
    if (Active == null || _Busy) return;
    setState(() {
      _Busy = true;
      _Status = '正在撤销预览租约…';
    });
    LanLink? Link;
    try {
      Link = await widget.Peer.Open(widget.Identity);
      await Link.Send(WireKind.DevPreviewClose, utf8.encode(Active.LeaseId));
      await Link.Read();
    } catch (_) {
    } finally {
      Link?.Close();
      _Countdown?.cancel();
      if (mounted) {
        setState(() {
          _Lease = null;
          _Busy = false;
          _Status = '预览租约已撤销，端口转发已关闭。';
        });
      }
    }
  }

  @override
  Widget build(BuildContext Context) {
    final Active = _Lease;
    final Left = Active?.SecondsLeft(DateTime.now()) ?? 0;
    return Scaffold(
      appBar: AppBar(title: Text('${widget.Peer.Name} · 开发预览')),
      body: MobileContent(
        child: ListView(
          padding: const EdgeInsets.all(16),
          children: [
            Card(
              child: Padding(
                padding: const EdgeInsets.all(14),
                child: Column(
                  crossAxisAlignment: CrossAxisAlignment.start,
                  children: [
                    Text(
                      '受限回环端口租约',
                      style: Theme.of(Context).textTheme.titleMedium,
                    ),
                    const SizedBox(height: 8),
                    Text(_Status),
                    const SizedBox(height: 12),
                    TextField(
                      controller: _LabelInput,
                      enabled: !_Busy && Active == null,
                      decoration: const InputDecoration(labelText: '项目标识'),
                    ),
                    const SizedBox(height: 8),
                    TextField(
                      controller: _PortInput,
                      enabled: !_Busy && Active == null,
                      keyboardType: TextInputType.number,
                      decoration: const InputDecoration(
                        labelText: '主机本机回环端口 (1024-65535)',
                        hintText: '例如 3000 / 5173 / 8080',
                      ),
                    ),
                    const SizedBox(height: 12),
                    Wrap(
                      spacing: 8,
                      children: [
                        for (final Minutes in const [5, 15, 30, 60])
                          ChoiceChip(
                            label: Text('$Minutes 分钟'),
                            selected: _TtlMinutes == Minutes,
                            onSelected: _Busy || Active != null
                                ? null
                                : (_) => setState(() => _TtlMinutes = Minutes),
                          ),
                      ],
                    ),
                    const SizedBox(height: 14),
                    if (Active == null)
                      FilledButton.icon(
                        onPressed: _Busy ? null : _OpenLease,
                        icon: const Icon(Icons.preview_outlined),
                        label: const Text('申请限时预览租约'),
                      )
                    else ...[
                      ListTile(
                        contentPadding: EdgeInsets.zero,
                        leading: const Icon(Icons.lock_clock),
                        title: Text(
                          '${Active.ProjectLabel} · 127.0.0.1:${Active.Port}',
                        ),
                        subtitle: Text(
                          '租约 ${Active.LeaseId} · 剩余 ${Left ~/ 60} 分 ${Left % 60} 秒',
                        ),
                      ),
                      FilledButton.tonalIcon(
                        onPressed: _Busy ? null : _RevokeLease,
                        icon: const Icon(Icons.stop_circle_outlined),
                        label: const Text('立即撤销预览'),
                      ),
                    ],
                  ],
                ),
              ),
            ),
          ],
        ),
      ),
    );
  }
}
