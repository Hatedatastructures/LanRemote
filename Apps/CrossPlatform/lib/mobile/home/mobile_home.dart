import 'dart:async';
import 'dart:convert';
import 'package:flutter/services.dart';
import 'package:material_ui/material_ui.dart';

import '../account_page.dart';
import '../add_device.dart';
import '../clipboard_page.dart';
import '../coloros_icons.dart';
import '../coloros_style.dart';
import '../desktop_page.dart';
import '../dev_preview_page.dart';
import '../device_detail_page.dart';
import '../device_directory.dart';
import '../device_identity.dart';
import '../files_page.dart';
import '../lan_link.dart';
import '../mobile_pairing.dart';
import '../native_bridges.dart';
import '../phone_host/phone_host_bridge.dart';
import '../nearby_devices.dart';
import '../qr_scanner_page.dart';
import '../relay.dart';
import '../relay_page.dart';
import '../settings_page.dart';
import '../task_center.dart';
import '../terminals_page.dart';
import '../transfer_queue.dart';
import '../udp_lan_discovery.dart';

part 'home_assistance_tab.dart';
part 'home_device_cards.dart';
part 'home_device_sync.dart';
part 'home_devices_tab.dart';
part 'home_dialogs.dart';
part 'home_profile_tab.dart';

/// 移动端极简 3 栏架构（我的设备 / 远程协助 / 我的），对标网易 UU远程移动端排版与交互体验。
class MobileHome extends StatefulWidget {
  const MobileHome({
    super.key,
    required this.LockedOnLeave,
    required this.ToggleLock,
  });

  final bool LockedOnLeave;
  final Future<String?> Function() ToggleLock;

  @override
  State<MobileHome> createState() => _MobileHomeState();
}

class _MobileHomeState extends State<MobileHome> with WidgetsBindingObserver {
  final _Store = MobileStore();
  final _Directory = DeviceDirectory();
  late final TaskCenterController _Tasks = TaskCenterController(_Store);
  late final TransferQueueController _Transfers =
      TransferQueueController(Store: _Store, Tasks: _Tasks);
  final _Navigator = GlobalKey<NavigatorState>();

  // 远程协助页表单状态
  final _AssistCode = TextEditingController();
  bool _AssistBusy = false;
  MobilePairing? _AssistAttempt;

  Widget? _DetailPage;
  int _DetailId = 0;
  int _TabIndex = 0; // 0: 我的设备, 1: 远程协助, 2: 我的
  String? _InspectedPeerFingerprint; // 平板方案 A 右侧悬浮设备详情抽屉当前选中的设备
  PairedDevice? _LastInspectedPeer; // 抽屉滑出动画期间保留内容，彻底杜绝关闭瞬间闪白抽搐
  double _DrawerDragDx = 0.0;
  String _ProfileSubPane = 'settings'; // 平板「我的」右侧分栏当前子页
  String _Query = '';
  bool _OnlineExpanded = true;
  bool _OfflineExpanded = true;
  bool _ProbingBackground = false;
  bool _SweepingStatus = false;
  bool _AppForeground = true;
  Timer? _StatusHeartbeatTimer;
  Set<String> _LastLanFingerprints = const {};
  final Map<String, DiscoveredLanHost> _LatestLanHosts = {};
  bool _InitialLoaded = false;
  String _AccountName = '';
  String _AccountSecretHex = '';
  List<int>? _AccountSecret;
  String _AccountTag = '';
  String? _RecentPeer, _RecentTask;
  DeviceIdentity? _Identity;
  RelayProfile? _Relay;
  List<PairedDevice> _Devices = [];
  String? _Issue;
  bool _Busy = false;
  bool _HapticsEnabled = true;

  static const _NavItems = [
    (Glyph: ColorOsGlyph.Devices, Label: '我的设备'),
    (Glyph: ColorOsGlyph.Assist, Label: '远程协助'),
    (Glyph: ColorOsGlyph.Account, Label: '我的'),
  ];

  void _SetState(VoidCallback Fn) {
    if (mounted) setState(Fn);
  }

  @override
  void initState() {
    super.initState();
    WidgetsBinding.instance.addObserver(this);
    TaskNotificationBridge.RegisterDeepLinkHandler(_HandleDeepLink);
    _StartStatusHeartbeat();
    unawaited(_Load());
  }

  void _StartStatusHeartbeat() {
    _StatusHeartbeatTimer?.cancel();
    _StatusHeartbeatTimer = Timer.periodic(
      const Duration(seconds: 3),
      (_) {
        if (_AppForeground && mounted) {
          unawaited(_QuickStatusSweep());
        }
      },
    );
  }

  @override
  void didChangeAppLifecycleState(AppLifecycleState State) {
    if (State == AppLifecycleState.resumed) {
      _AppForeground = true;
      _StartStatusHeartbeat();
      unawaited(_QuickStatusSweep());
      unawaited(_ProbeDevicesSilently());
    } else if (State == AppLifecycleState.paused ||
        State == AppLifecycleState.inactive) {
      _AppForeground = false;
      _StatusHeartbeatTimer?.cancel();
      _StatusHeartbeatTimer = null;
    }
  }

  @override
  void dispose() {
    _StatusHeartbeatTimer?.cancel();
    _AssistAttempt?.Cancel();
    _AssistAttempt = null;
    TaskNotificationBridge.UnregisterDeepLinkHandler(_HandleDeepLink);
    WidgetsBinding.instance.removeObserver(this);
    _Directory.Dispose();
    _AssistCode.dispose();
    _Transfers.dispose();
    _Tasks.dispose();
    super.dispose();
  }

  void _SelectTab(int Next) {
    if (Next == _TabIndex) return;
    setState(() {
      _TabIndex = Next;
      _InspectedPeerFingerprint = null;
      _Issue = null;
    });
  }

  void _HandleDeepLink(String Link) {
    if (!mounted) return;
    _SelectTab(0);
  }

  Future<void> _Load() async {
    _Busy = true;
    _Issue = null;
    try {
      final Loaded = await Future.wait<Object?>([
        _Store.Read('devices'),
        _Directory.Load(),
        DeviceIdentity.Load(_Store),
        _Store.Read('relay'),
        _Store.Read('recent'),
        _Store.Read('account'),
        _Store.Read('preferences'),
      ]);
      final Saved = Loaded[0] as String?;
      final Identity = Loaded[2] as DeviceIdentity;
      final Profile = Loaded[3] as String?;
      final Recent = Loaded[4] as String?;
      final AccountRaw = Loaded[5] as String?;
      final PrefRaw = Loaded[6] as String?;

      final RawDevices = Saved == null
          ? <PairedDevice>[]
          : (jsonDecode(Saved) as List)
                .cast<Map<String, dynamic>>()
                .map(PairedDevice.FromJson)
                .toList();
      final Devices = PairedDevice.Deduplicate(RawDevices);
      if (Devices.length != RawDevices.length) {
        unawaited(
          _Store
              .Write(
                'devices',
                jsonEncode(Devices.map((Device) => Device.ToJson()).toList()),
              )
              .catchError((Object _) {}),
        );
      }
      final Relay = Profile == null || Profile.isEmpty
          ? null
          : RelayProfile.FromJson(jsonDecode(Profile));
      final Last = Recent == null ? null : jsonDecode(Recent) as Map;
      if (AccountRaw != null && AccountRaw.isNotEmpty) {
        try {
          final AccountData = jsonDecode(AccountRaw) as Map<String, dynamic>;
          _AccountName =
              (AccountData['name'] as String? ?? '').trim().toLowerCase();
          _AccountSecretHex =
              (AccountData['secretHex'] as String? ?? '').trim().toLowerCase();
          _AccountSecret = HexToSecretBytes(_AccountSecretHex);
          _AccountTag = _AccountSecret == null
              ? ''
              : DeriveAccountLanTag(_AccountSecret!);
          unawaited(
            PhoneHostChannel.SyncAccountCredentials(
              _AccountTag,
              _AccountSecretHex,
            ),
          );
        } catch (_) {}
      }
      if (PrefRaw != null && PrefRaw.isNotEmpty) {
        try {
          final Pref = jsonDecode(PrefRaw) as Map<String, dynamic>;
          _HapticsEnabled = Pref['haptics'] as bool? ?? true;
          HapticCue.Enabled = _HapticsEnabled;
        } catch (_) {}
      }

      // 首帧绘制前执行最多 180ms 的并行局域网极速探活（局域网通常 3-10ms 返回），
      // 彻底消除冷启动时「空态 → 全部灰白离线 → 骤然跳变在线」的狂闪。
      if (Devices.isNotEmpty && Identity.Certificate != 'fixture') {
        try {
          await Future.wait(
            Devices.map((Peer) async {
              final Reachable = await _Directory.QuickPingLan(Peer);
              _Directory.SetOnline(Peer.Fingerprint, Reachable);
            }),
          ).timeout(const Duration(milliseconds: 180));
        } catch (_) {}
      }

      if (mounted) {
        setState(() {
          _Identity = Identity;
          _Devices = Devices;
          _Relay = Relay;
          _RecentPeer = Last?['peer'];
          _RecentTask = Last?['task'];
          _InitialLoaded = true;
          _Busy = false;
        });
      }
      unawaited(_LoadExtendedPreferences());
      unawaited(_ProbeDevicesSilently());
    } catch (_) {
      if (mounted) {
        setState(() {
          _Issue = '无法读取安全存储，请解锁设备并重试。';
          _InitialLoaded = true;
          _Busy = false;
        });
      }
    } finally {
      _Busy = false;
    }
  }

  Future<void> _LoadExtendedPreferences() async {
    try {
      await _Tasks.Load();
      await _Transfers.Load();
      await TaskNotificationBridge.ConsumePendingLink();
    } catch (_) {}
  }

  Future<void> _Save(List<PairedDevice> Devices) async {
    final Cleaned = PairedDevice.Deduplicate(Devices);
    await _Store.Write(
      'devices',
      jsonEncode(Cleaned.map((Device) => Device.ToJson()).toList()),
    );
    if (mounted) {
      setState(() {
        _Devices = Cleaned;
        _Issue = null;
      });
    }
  }

  PairedDevice _WithAccountSecret(PairedDevice Peer) {
    final Secret = _AccountSecret;
    if (Secret == null || Secret.length != 32) return Peer;
    if (Peer.AccountLanSecret != null && Peer.AccountLanSecret!.length == 32) {
      return Peer;
    }
    return PairedDevice(
      Peer.Name,
      Peer.Address,
      Peer.Port,
      Peer.Fingerprint,
      Relay: Peer.Relay,
      HasLan: Peer.HasLan,
      AccountLanSecret: Secret,
    );
  }

  void _Open(PairedDevice Peer, String Mode) {
    if (_Identity == null) return;
    final Flag = switch (Mode) {
      '文件' => 1,
      '剪贴板' => 16,
      '终端' => 2,
      _ => 4,
    };
    final Supported = _Directory.Capabilities[Peer.Fingerprint];
    if (Supported != null && Supported & Flag == 0) {
      setState(() => _Issue = '当前主机未提供$Mode，请在电脑端核对版本与权限。');
      HapticCue.ErrorReject();
      return;
    }
    final ActivePeer = _WithAccountSecret(Peer);
    if (Mode == '桌面' || Mode == '只看' || Mode == '副屏') {
      final DesktopPage = MobileDesktopPage(
        ActivePeer,
        _Identity!,
        ViewOnly: Mode == '只看',
        ExtendSecondScreen: Mode == '副屏',
        BackdropBytes: _Directory.Thumbnails[ActivePeer.Fingerprint],
        InitialVirtualDisplayReady:
            _Directory.HostSpecs[ActivePeer.Fingerprint]?.VirtualDisplayReady ??
            false,
      );
      setState(() {
        _InspectedPeerFingerprint = null;
        _RecentPeer = Peer.Fingerprint;
        _RecentTask = Mode;
        _Issue = null;
      });
      unawaited(
        _Store.UpdateMap('recent', (Fields) {
          Fields['peer'] = Peer.Fingerprint;
          Fields['task'] = Mode;
        }).catchError((Object _) {}),
      );
      // 远控桌面直接压入外层持久 Navigator（底层主页全程常驻不销毁，彻底消除连接/返回黑闪与抽搐）。
      unawaited(
        Navigator.of(context).push<void>(
          ColorOsDesktopPageRoute((_) => DesktopPage),
        ),
      );
      return;
    }
    final Page = switch (Mode) {
      '终端' => TerminalsPage(ActivePeer, _Identity!, Tasks: _Tasks),
      '文件' =>
        MobileFilesPage(ActivePeer, _Identity!, Tasks: _Tasks, Queue: _Transfers),
      '剪贴板' => MobileClipboardPage(ActivePeer, _Identity!),
      '开发预览' => DevPreviewPage(ActivePeer, _Identity!),
      _ => null,
    };
    if (Page == null) return;
    setState(() {
      _DetailPage = Page;
      _DetailId++;
      _RecentPeer = Peer.Fingerprint;
      _RecentTask = Mode;
      _Issue = null;
    });
    unawaited(
      _Store.UpdateMap('recent', (Fields) {
        Fields['peer'] = Peer.Fingerprint;
        Fields['task'] = Mode;
      }).catchError((Object _) {}),
    );
  }

  Future<void> _ApplyAccountResult(AccountLanResult Saved) async {
    await _Store.Write(
      'account',
      jsonEncode({
        'name': Saved.Name,
        'secretHex': Saved.SecretHex,
        'tag': Saved.Tag,
      }),
    );
    if (!mounted) return;
    setState(() {
      _AccountName = Saved.Name;
      _AccountSecretHex = Saved.SecretHex;
      _AccountSecret = HexToSecretBytes(Saved.SecretHex);
      _AccountTag = Saved.Tag;
    });
    unawaited(PhoneHostChannel.SyncAccountCredentials(Saved.Tag, Saved.SecretHex));
  }

  Future<void> _SaveAccountName() async {
    final Saved = await Navigator.push<AccountLanResult>(
      context,
      ColorOsPageRoute(
        (_) => AccountPage(
          InitialName: _AccountName,
          InitialSecretHex: _AccountSecretHex,
          PairedCount: _Devices.length,
          Identity: _Identity,
        ),
      ),
    );
    if (Saved == null || !mounted) return;
    await _ApplyAccountResult(Saved);
  }

  DeviceDetailPage _BuildDeviceDetailWidget(
    PairedDevice Peer, {
    bool Embedded = false,
    VoidCallback? OnClose,
  }) {
    final Identity = _Identity;
    return DeviceDetailPage(
      key: ValueKey('detail_${Peer.Fingerprint}'),
      Peer: Peer,
      Labels: _Directory.For(Peer),
      Online: _Directory.Status[Peer.Fingerprint] == '在线',
      StatusRevision: _Directory.StatusRevision,
      ReadOnline: () => _Directory.Status[Peer.Fingerprint] == '在线',
      Thumbnail: _Directory.Thumbnails[Peer.Fingerprint],
      Specs: _Directory.HostSpecs[Peer.Fingerprint],
      OnRefreshSpecs: Identity == null || Identity.Certificate == 'fixture'
          ? null
          : () async {
              final Info = await _Directory.FetchHostSpecs(
                _WithAccountSecret(Peer),
                Identity,
              );
              if (Info != null) {
                _Directory.SetOnline(Peer.Fingerprint, true);
                if (mounted) setState(() {});
              }
              return Info;
            },
      OnOpenMode: (Mode) => _Open(Peer, Mode),
      OnWake: () => _WakeHost(Peer),
      OnEditLabels: () => _Labels(Peer),
      OnRemove: () async {
        final Removed = await _Forget(Peer);
        if (Removed && mounted && _InspectedPeerFingerprint == Peer.Fingerprint) {
          setState(() => _InspectedPeerFingerprint = null);
        }
        return Removed;
      },
      Embedded: Embedded,
      OnClose: OnClose,
    );
  }

  Future<void> _OpenDeviceDetail(
    PairedDevice Peer, {
    bool TabletDrawer = false,
  }) async {
    if (TabletDrawer) {
      HapticCue.Detent();
      setState(() {
        _LastInspectedPeer = Peer;
        _InspectedPeerFingerprint = Peer.Fingerprint;
        _DrawerDragDx = 0.0;
      });
      return;
    }
    await Navigator.push<void>(
      context,
      ColorOsPageRoute((_) => _BuildDeviceDetailWidget(Peer)),
    );
  }

  @override
  Widget build(BuildContext Context) => LayoutBuilder(
    builder: (Context, Bounds) {
      final IsLandscapeTablet = Bounds.maxWidth >= 840 && Bounds.maxHeight >= 460;
      final IsTabletGrid = Bounds.maxWidth >= 600;
      final Inspected = _InspectedPeerFingerprint == null
          ? null
          : _Devices
                .where((D) => D.Fingerprint == _InspectedPeerFingerprint)
                .firstOrNull;
      if (Inspected != null) {
        _LastInspectedPeer = Inspected;
      }

      if (!IsLandscapeTablet) {
        final HomeScaffold = ColorOsBackdrop(
          Child: Stack(
            fit: StackFit.expand,
            children: [
              Scaffold(
                backgroundColor: Colors.transparent,
                extendBody: true,
                body: IndexedStack(
                  index: _TabIndex,
                  children: [
                    _DevicesTab(
                      Context,
                      IsGrid: IsTabletGrid,
                      IsWide: false,
                    ),
                    _AssistTab(Context, IsWide: false, IsMedium: IsTabletGrid),
                    _ProfileTab(Context, IsWide: false, IsMedium: IsTabletGrid),
                  ],
                ),
                bottomNavigationBar: LiquidGlassTabBar(
                  Items: _NavItems,
                  SelectedIndex: _TabIndex,
                  OnSelected: _SelectTab,
                ),
              ),
              if (IsTabletGrid)
                _TabletDetailOverlay(
                  Context,
                  Peer: Inspected,
                  DrawerWidth: 380,
                ),
            ],
          ),
        );
        return _DetailNavigator(
          BaseKey: const ValueKey('home'),
          BaseChild: HomeScaffold,
        );
      }

      // 平板横屏（方案 A）：单一统一 ColorOsBackdrop + 左侧居中悬浮胶囊 + 全幅自适应主舞台
      final TabletStage = Stack(
        fit: StackFit.expand,
        children: [
          IndexedStack(
            index: _TabIndex,
            children: [
              _DevicesTab(Context, IsGrid: true, IsWide: true),
              _AssistTab(Context, IsWide: true, IsMedium: false),
              _ProfileTab(Context, IsWide: true, IsMedium: false),
            ],
          ),
          _TabletDetailOverlay(
            Context,
            Peer: Inspected,
            DrawerWidth: 404,
          ),
        ],
      );

      return ColorOsBackdrop(
        Child: Scaffold(
          backgroundColor: Colors.transparent,
          body: Row(
            children: [
              ColorOsTabletRail(
                Items: _NavItems,
                SelectedIndex: _TabIndex,
                OnSelected: (Next) {
                  if (_DetailPage != null) {
                    setState(() => _DetailPage = null);
                  }
                  _SelectTab(Next);
                },
              ),
              Expanded(
                child: _DetailNavigator(
                  BaseKey: const ValueKey('tablet_stage'),
                  BaseChild: TabletStage,
                ),
              ),
            ],
          ),
        ),
      );
    },
  );

  Widget _DetailNavigator({
    required ValueKey<String> BaseKey,
    required Widget BaseChild,
  }) =>
      NavigatorPopHandler<Object?>(
        enabled: _DetailPage != null || _InspectedPeerFingerprint != null,
        onPopWithResult: (Result) {
          if (_DetailPage != null) {
            _Navigator.currentState?.maybePop(Result);
          } else if (_InspectedPeerFingerprint != null && mounted) {
            setState(() {
              _InspectedPeerFingerprint = null;
              _DrawerDragDx = 0.0;
            });
          }
        },
        child: Navigator(
          key: _Navigator,
          pages: [
            ColorOsTransitionPage<void>(key: BaseKey, Child: BaseChild),
            if (_DetailPage != null)
              ColorOsTransitionPage<void>(
                key: ValueKey(_DetailId),
                Child: _DetailPage!,
              ),
          ],
          onDidRemovePage: (Page) {
            if (Page.key == ValueKey(_DetailId) && mounted) {
              setState(() => _DetailPage = null);
            }
          },
        ),
      );

  Widget _NoticeBanner(BuildContext Context, Color Accent) {
    final Dark = Theme.of(Context).brightness == Brightness.dark;
    return Container(
      padding: const EdgeInsets.symmetric(horizontal: 14, vertical: 10),
      decoration: BoxDecoration(
        color: ColorOsPalette.Surface(Dark),
        borderRadius: BorderRadius.circular(14),
        border: Border.all(color: Accent.withValues(alpha: 0.28)),
      ),
      child: Row(
        children: [
          Icon(Icons.info_outline_rounded, color: Accent, size: 18),
          const SizedBox(width: 10),
          Expanded(
            child: Text(
              _Issue!,
              style: Theme.of(Context).textTheme.bodyMedium,
            ),
          ),
          TextButton(
            onPressed: () => setState(() => _Issue = null),
            child: const Text('知道了'),
          ),
        ],
      ),
    );
  }
}
