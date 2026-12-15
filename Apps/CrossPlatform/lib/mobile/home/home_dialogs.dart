part of 'mobile_home.dart';

extension _HomeDialogs on _MobileHomeState {
  /// 方案 1：当发现的局域网主机尚未匹配同账号、也未开启可信局域网直连时，给出清晰的直连引导。
  Future<void> _ShowLanConnectSheet(DiscoveredLanHost Host) async {
    final Dark = Theme.of(context).brightness == Brightness.dark;
    final Accent = ColorOsPalette.Accent(Dark);
    final Mint = ColorOsPalette.AccentMint(Dark);
    final Ink = ColorOsPalette.Ink(Dark);
    final Muted = ColorOsPalette.Muted(Dark);
    final Hairline = ColorOsPalette.Hairline(Dark);

    final Choice = await showModalBottomSheet<String>(
      context: context,
      backgroundColor: ColorOsPalette.Surface(Dark),
      showDragHandle: true,
      builder: (Sheet) => SafeArea(
        child: Padding(
          padding: const EdgeInsets.fromLTRB(18, 2, 18, 20),
          child: ConstrainedBox(
            constraints: const BoxConstraints(maxWidth: 460),
            child: ListView(
              shrinkWrap: true,

              children: [
                Text(
                  '连接到 ${Host.Name}',
                  style: Theme.of(Sheet).textTheme.titleLarge,
                ),
                const SizedBox(height: 4),
                Text(
                  '${Host.Address} · 请选择免批准直连或配对方式',
                  style: TextStyle(fontSize: 13, color: Muted),
                ),
                const SizedBox(height: 14),
                ListTile(
                  shape: RoundedRectangleBorder(
                    borderRadius: BorderRadius.circular(14),
                  ),
                  leading: LuminousIconBadge(
                    Glyph: ColorOsGlyph.TeamShield,
                    Tone: Mint,
                    Size: 38,
                  ),
                  title: Text(
                    _AccountName.isEmpty ? '登录同账号免批准直连' : '切换/核对同账号',
                    style: TextStyle(
                      color: Ink,
                      fontSize: 15,
                      fontWeight: FontWeight.w600,
                    ),
                  ),
                  subtitle: Text(
                    '与电脑端输入相同离线账号密码，以后同局域网一点秒连',
                    style: TextStyle(fontSize: 12.5, color: Muted),
                  ),
                  onTap: () => Navigator.pop(Sheet, 'account'),
                ),
                Divider(height: 8, thickness: 0.5, color: Hairline),
                ListTile(
                  shape: RoundedRectangleBorder(
                    borderRadius: BorderRadius.circular(14),
                  ),
                  leading: LuminousIconBadge(
                    Glyph: ColorOsGlyph.Add,
                    Tone: Accent,
                    Size: 38,
                  ),
                  title: Text(
                    '扫码或输入添加码配对',
                    style: TextStyle(
                      color: Ink,
                      fontSize: 15,
                      fontWeight: FontWeight.w600,
                    ),
                  ),
                  subtitle: Text(
                    '配对一次后永久记住设备，之后直接进入桌面',
                    style: TextStyle(fontSize: 12.5, color: Muted),
                  ),
                  onTap: () => Navigator.pop(Sheet, 'pair'),
                ),
                const SizedBox(height: 10),
                Padding(
                  padding: const EdgeInsets.symmetric(horizontal: 10),
                  child: Text(
                    '提示：如果是在家里私人网络，也可以直接在电脑端「本机接收」开启「信任当前局域网免批准直连」，无需登录账号即可一键直连。',
                    style: TextStyle(fontSize: 12, height: 1.45, color: Muted),
                  ),
                ),
              ],
            ),
          ),
        ),
      ),
    );
    if (!mounted || Choice == null) return;
    if (Choice == 'account') {
      await _SaveAccountName();
      if (!mounted) return;
      if (Host.MatchesAccount(_AccountTag) && _AccountSecret != null) {
        await _SelectLanHost(Host);
      }
    } else if (Choice == 'pair') {
      await _Add(Host.Fingerprint);
    }
  }

  Future<bool> _Forget(PairedDevice Peer) async {
    if (_Busy) return false;
    _SetState(() => _Busy = true);
    try {
      final Allow = await showDialog<bool>(
        context: context,
        builder: (Context) => AlertDialog(
          title: Text('移除 ${Peer.Name}？'),
          content: const Text('从本机移除并清理关联记录。主机上的授权可在电脑端随时撤销。'),
          actions: [
            TextButton(
              onPressed: () => Navigator.pop(Context),
              child: const Text('取消'),
            ),
            FilledButton(
              onPressed: () => Navigator.pop(Context, true),
              child: const Text('移除'),
            ),
          ],
        ),
      );
      if (Allow == true && mounted) {
        await _Save(
          _Devices.where(
            (Other) => Other.Fingerprint != Peer.Fingerprint,
          ).toList(),
        );
        await _Directory.RemoveDevice(Peer.Fingerprint);
        await _Transfers.PurgeDevice(Peer.Fingerprint);
        await _Tasks.PurgeDevice(Peer.Fingerprint);
        await _Store.UpdateMap(
          'viewports',
          (All) => All.remove(Peer.Fingerprint),
        );
        if (_RecentPeer == Peer.Fingerprint && mounted) {
          _SetState(() {
            _DetailPage = null;
            _RecentPeer = null;
            _RecentTask = null;
          });
          await _Store.Write('recent', '{}');
        }
        await _Store.UpdateMap(
          'terminals',
          (All) => All.remove(Peer.Fingerprint),
        );
        return true;
      }
      return false;
    } catch (_) {
      _SetState(() => _Issue = '无法保存设备变更。');
      return false;
    } finally {
      _SetState(() => _Busy = false);
    }
  }

  /// 方案 A 右侧悬浮圆角设备详情抽屉：
  /// 保留滑出期完整内容（零闪白抽搐）+ 支持向右阻尼跟手滑动关闭。
  Widget _TabletDetailOverlay(
    BuildContext Context, {
    required PairedDevice? Peer,
    required double DrawerWidth,
  }) {
    final Dark = Theme.of(Context).brightness == Brightness.dark;
    final Open = Peer != null;
    final DisplayPeer = Peer ?? _LastInspectedPeer;
    final Insets = MediaQuery.paddingOf(Context);
    final DragFraction = Open
        ? (_DrawerDragDx / DrawerWidth).clamp(0.0, 1.0)
        : 0.0;

    return IgnorePointer(
      ignoring: !Open,
      child: Stack(
        fit: StackFit.expand,
        children: [
          AnimatedOpacity(
            opacity: Open ? (1.0 - DragFraction * 0.75) : 0.0,
            duration:
                _DrawerDragDx > 0 || MediaQuery.disableAnimationsOf(Context)
                ? Duration.zero
                : const Duration(milliseconds: 240),
            curve: const Cubic(0.22, 1.0, 0.36, 1.0),
            child: GestureDetector(
              behavior: HitTestBehavior.opaque,
              onTap: () => _SetState(() {
                _InspectedPeerFingerprint = null;
                _DrawerDragDx = 0.0;
              }),
              child: ColoredBox(
                color: Colors.black.withValues(alpha: Dark ? 0.44 : 0.16),
              ),
            ),
          ),
          Align(
            alignment: Alignment.centerRight,
            child: GestureDetector(
              onHorizontalDragUpdate: (Details) {
                if (!Open) return;
                _SetState(() {
                  _DrawerDragDx = (_DrawerDragDx + Details.delta.dx).clamp(
                    0.0,
                    DrawerWidth,
                  );
                });
              },
              onHorizontalDragEnd: (Details) {
                if (!Open) return;
                final Velocity = Details.velocity.pixelsPerSecond.dx;
                if (_DrawerDragDx > DrawerWidth * 0.28 || Velocity > 420) {
                  HapticCue.Detent();
                  _SetState(() {
                    _InspectedPeerFingerprint = null;
                    _DrawerDragDx = 0.0;
                  });
                } else {
                  _SetState(() => _DrawerDragDx = 0.0);
                }
              },
              onHorizontalDragCancel: () {
                if (_DrawerDragDx != 0.0) {
                  _SetState(() => _DrawerDragDx = 0.0);
                }
              },
              child: AnimatedSlide(
                offset: Open
                    ? Offset(DragFraction, 0.0)
                    : const Offset(1.06, 0.0),
                duration:
                    _DrawerDragDx > 0 || MediaQuery.disableAnimationsOf(Context)
                    ? Duration.zero
                    : const Duration(milliseconds: 280),
                curve: const Cubic(0.22, 1.0, 0.36, 1.0),
                onEnd: () {
                  if (!Open && _LastInspectedPeer != null && mounted) {
                    _SetState(() => _LastInspectedPeer = null);
                  }
                },
                child: Padding(
                  padding: EdgeInsets.fromLTRB(
                    12,
                    Insets.top + 12,
                    14 + Insets.right,
                    Insets.bottom + 12,
                  ),
                  child: SizedBox(
                    width: DrawerWidth,
                    child: DecoratedBox(
                      decoration: BoxDecoration(
                        borderRadius: BorderRadius.circular(26),
                        boxShadow: [
                          BoxShadow(
                            color: Colors.black.withValues(
                              alpha: Dark ? 0.46 : 0.14,
                            ),
                            blurRadius: 34,
                            spreadRadius: -6,
                            offset: const Offset(-6, 12),
                          ),
                        ],
                      ),
                      child: ClipRRect(
                        borderRadius: BorderRadius.circular(26),
                        child: DecoratedBox(
                          position: DecorationPosition.foreground,
                          decoration: BoxDecoration(
                            borderRadius: BorderRadius.circular(26),
                            border: Border.all(
                              color: Dark
                                  ? Colors.white.withValues(alpha: 0.09)
                                  : Colors.black.withValues(alpha: 0.06),
                              width: 0.8,
                            ),
                          ),
                          child: Material(
                            color: ColorOsPalette.Canvas(Dark),
                            child: DisplayPeer == null
                                ? const SizedBox.shrink()
                                : _BuildDeviceDetailWidget(
                                    DisplayPeer,
                                    Embedded: true,
                                    OnClose: () {
                                      _SetState(() {
                                        _InspectedPeerFingerprint = null;
                                        _DrawerDragDx = 0.0;
                                      });
                                    },
                                  ),
                          ),
                        ),
                      ),
                    ),
                  ),
                ),
              ),
            ),
          ),
        ],
      ),
    );
  }
}
