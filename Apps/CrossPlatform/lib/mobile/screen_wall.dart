import 'dart:async';
import 'dart:typed_data';

import 'package:material_ui/material_ui.dart';

import 'coloros_icons.dart';
import 'coloros_style.dart';
import 'device_directory.dart';
import 'device_identity.dart';
import 'lan_link.dart';
import 'mobile_pairing.dart';

/// 单台受控主机屏幕墙采样快照（覆盖 W02）。
class WallSnapshot {
  const WallSnapshot({
    required this.Peer,
    this.JpegBytes,
    this.CapturedAtMs = 0,
    this.StatusText = '等待采样',
    this.Anomaly = false,
  });

  final PairedDevice Peer;
  final Uint8List? JpegBytes;
  final int CapturedAtMs;
  final String StatusText;
  final bool Anomaly;

  bool get Stale {
    if (CapturedAtMs <= 0) return false;
    return DateTime.now().millisecondsSinceEpoch - CapturedAtMs > 5000;
  }
}

/// 多机只读屏幕墙：PC 3×3 / 平板 2×2 / 手机异常优先列表，低频采样不挤占带宽，一键接管单机。
class ScreenWallPage extends StatefulWidget {
  const ScreenWallPage({
    super.key,
    required this.Devices,
    required this.Directory,
    required this.Identity,
    required this.OnTakeover,
    this.AutoStartPolling = true,
  });

  final List<PairedDevice> Devices;
  final DeviceDirectory Directory;
  final DeviceIdentity Identity;
  final void Function(PairedDevice Peer) OnTakeover;
  final bool AutoStartPolling;

  @override
  State<ScreenWallPage> createState() => _ScreenWallPageState();
}

class _ScreenWallPageState extends State<ScreenWallPage> {
  final _Snapshots = <String, WallSnapshot>{};
  Timer? _Ticker;
  bool _Polling = false;
  bool _AutoRefresh = true;

  @override
  void initState() {
    super.initState();
    for (final Peer in widget.Devices) {
      _Snapshots[Peer.Fingerprint] = WallSnapshot(
        Peer: Peer,
        StatusText: widget.Directory.Status[Peer.Fingerprint] ?? '准备采样',
      );
    }
    if (widget.AutoStartPolling) {
      unawaited(_SampleAll());
      _Ticker = Timer.periodic(const Duration(seconds: 3), (_) {
        if (_AutoRefresh) unawaited(_SampleAll());
      });
    }
  }

  @override
  void dispose() {
    _Ticker?.cancel();
    super.dispose();
  }

  Future<void> _SampleAll() async {
    if (_Polling || !mounted) return;
    _Polling = true;
    try {
      for (var I = 0; I < widget.Devices.length; I += 3) {
        if (!mounted) return;
        await Future.wait(widget.Devices.skip(I).take(3).map(_SampleOne));
        if (mounted) setState(() {});
      }
    } finally {
      _Polling = false;
    }
  }

  Future<void> _SampleOne(PairedDevice Peer) async {
    LanLink? Link;
    try {
      Link = await Peer.Open(widget.Identity);
      await Link.Send(WireKind.PreviewSnapshotReq);
      final Reply = await Link.Read(const Duration(seconds: 4));
      if (Reply.Kind != WireKind.PreviewSnapshotData) {
        _Snapshots[Peer.Fingerprint] = WallSnapshot(
          Peer: Peer,
          StatusText: '主机版本暂不支持屏幕墙采样',
          Anomaly: true,
        );
        return;
      }
      if (Reply.Body.length <= 12) {
        _Snapshots[Peer.Fingerprint] = WallSnapshot(
          Peer: Peer,
          StatusText: '隐私屏或锁屏保护中（已清空画面）',
          Anomaly: false,
        );
        return;
      }
      final View = ByteData.sublistView(Reply.Body);
      final Ts = View.getUint64(0);
      final Jpeg = Uint8List.sublistView(Reply.Body, 12);
      _Snapshots[Peer.Fingerprint] = WallSnapshot(
        Peer: Peer,
        JpegBytes: Jpeg,
        CapturedAtMs: Ts,
        StatusText: '只读预览正常',
        Anomaly: false,
      );
    } on PeerRejected catch (Error) {
      _Snapshots[Peer.Fingerprint] = WallSnapshot(
        Peer: Peer,
        StatusText: Error.Code == 1 ? '已撤销授权（已清缓存）' : Error.Message,
        Anomaly: true,
      );
    } catch (_) {
      final Prev = _Snapshots[Peer.Fingerprint];
      _Snapshots[Peer.Fingerprint] = WallSnapshot(
        Peer: Peer,
        JpegBytes: Prev?.JpegBytes,
        CapturedAtMs: Prev?.CapturedAtMs ?? 0,
        StatusText: '失联或超时',
        Anomaly: true,
      );
    } finally {
      Link?.Close();
    }
  }

  @override
  Widget build(BuildContext Context) {
    final Items = widget.Devices
        .map((D) => _Snapshots[D.Fingerprint] ?? WallSnapshot(Peer: D))
        .toList()
      ..sort((A, B) {
        final ScoreA = (A.Anomaly || A.Stale) ? 0 : 1;
        final ScoreB = (B.Anomaly || B.Stale) ? 0 : 1;
        return ScoreA.compareTo(ScoreB);
      });

    return ColorOsBackdrop(
      Child: Scaffold(
        backgroundColor: Colors.transparent,
        appBar: AppBar(
          leading: Padding(
            padding: const EdgeInsets.all(8),
            child: GlassCircleAction(
              Glyph: ColorOsGlyph.Back,
              TooltipText: '返回',
              OnPressed: () => Navigator.maybePop(Context),
            ),
          ),
          title: Text('多机只读屏幕墙 (${Items.length})'),
          actions: [
            GlassCircleAction(
              Glyph: _AutoRefresh ? ColorOsGlyph.ScreenWall : ColorOsGlyph.Play,
              TooltipText: _AutoRefresh ? '暂停自动刷新' : '恢复自动刷新',
              OnPressed: () => setState(() => _AutoRefresh = !_AutoRefresh),
            ),
            const SizedBox(width: 8),
            Padding(
              padding: const EdgeInsets.only(right: 12),
              child: GlassCircleAction(
                Glyph: ColorOsGlyph.Refresh,
                TooltipText: '立即刷新全部',
                OnPressed: _SampleAll,
              ),
            ),
          ],
        ),
        body: SafeArea(
        child: LayoutBuilder(
          builder: (Context, Bounds) {
            if (Items.isEmpty) {
              return const Center(child: Text('暂无已配对主机可加入屏幕墙。'));
            }
            if (Bounds.maxWidth < 680) {
              // 手机端：异常优先列表视图，避免 9 宫格过小看不清。
              return ListView.builder(
                padding: const EdgeInsets.all(12),
                itemCount: Items.length,
                itemBuilder: (_, Index) => _WallCard(Context, Items[Index]),
              );
            }
            final Columns = Bounds.maxWidth >= 1100 ? 3 : 2;
            return GridView.builder(
              padding: const EdgeInsets.all(12),
              gridDelegate: SliverGridDelegateWithFixedCrossAxisCount(
                crossAxisCount: Columns,
                crossAxisSpacing: 12,
                mainAxisSpacing: 12,
                childAspectRatio: 1.35,
              ),
              itemCount: Items.length,
              itemBuilder: (_, Index) => _WallCard(Context, Items[Index]),
            );
          },
        ),
      ),
    ),
    );
  }

  Widget _WallCard(BuildContext Context, WallSnapshot Item) {
    final TimeText = Item.CapturedAtMs > 0
        ? DateTime.fromMillisecondsSinceEpoch(Item.CapturedAtMs)
            .toLocal()
            .toString()
            .substring(11, 19)
        : '--:--:--';
    final Bad = Item.Anomaly || Item.Stale;
    return Card(
      clipBehavior: Clip.antiAlias,
      child: Column(
        crossAxisAlignment: CrossAxisAlignment.stretch,
        children: [
          Expanded(
            child: Container(
              color: Colors.black87,
              alignment: Alignment.center,
              child: Item.JpegBytes != null
                  ? Image.memory(Item.JpegBytes!, fit: BoxFit.contain, gaplessPlayback: true)
                  : Column(
                      mainAxisSize: MainAxisSize.min,
                      children: [
                        Icon(Bad ? Icons.warning_amber_rounded : Icons.desktop_windows,
                            color: Bad ? Colors.amber : Colors.white54),
                        const SizedBox(height: 6),
                        Text(Item.StatusText,
                            style: const TextStyle(color: Colors.white70, fontSize: 12),
                            textAlign: TextAlign.center),
                      ],
                    ),
            ),
          ),
          Padding(
            padding: const EdgeInsets.symmetric(horizontal: 10, vertical: 8),
            child: Row(
              children: [
                Expanded(
                  child: Column(
                    crossAxisAlignment: CrossAxisAlignment.start,
                    children: [
                      Text(Item.Peer.Name, maxLines: 1, overflow: TextOverflow.ellipsis),
                      Text(
                        '${Item.Stale ? '画面过期 · ' : ''}${Item.StatusText} · $TimeText',
                        style: Theme.of(Context).textTheme.bodySmall,
                        maxLines: 1,
                        overflow: TextOverflow.ellipsis,
                      ),
                    ],
                  ),
                ),
                FilledButton.tonal(
                  onPressed: () => widget.OnTakeover(Item.Peer),
                  child: const Text('接管'),
                ),
              ],
            ),
          ),
        ],
      ),
    );
  }
}
