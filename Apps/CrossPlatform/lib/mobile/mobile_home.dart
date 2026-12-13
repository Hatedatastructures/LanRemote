import 'dart:async';
import 'dart:convert';
import 'package:flutter/services.dart';
import 'package:material_ui/material_ui.dart';

import 'account_page.dart';
import 'add_device.dart';
import 'clipboard_page.dart';
import 'coloros_icons.dart';
import 'coloros_style.dart';
import 'desktop_page.dart';
import 'dev_preview_page.dart';
import 'device_detail_page.dart';
import 'device_directory.dart';
import 'device_identity.dart';
import 'files_page.dart';
import 'lan_link.dart';
import 'mobile_pairing.dart';
import 'native_bridges.dart';
import 'nearby_devices.dart';
import 'qr_scanner_page.dart';
import 'relay.dart';
import 'relay_page.dart';
import 'settings_page.dart';
import 'task_center.dart';
import 'terminals_page.dart';
import 'transfer_queue.dart';
import 'udp_lan_discovery.dart';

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

  Future<void> _Add([String? Expected, String? InitialCode]) async {
    if (_Busy || _Identity == null) return;
    setState(() => _Busy = true);
    try {
      final Peer = await Navigator.push<PairedDevice>(
        context,
        ColorOsPageRoute(
          (_) => AddMobileDevice(
            _Identity!,
            ExpectedFingerprint: Expected,
            Relay: _Relay,
            InitialCode: InitialCode,
          ),
        ),
      );
      if (Peer != null && mounted) {
        await _Save([
          Peer.Merge(
            _Devices.where((Other) => Other.Fingerprint == Peer.Fingerprint)
                .firstOrNull,
          ),
          ..._Devices.where((Other) => Other.Fingerprint != Peer.Fingerprint),
        ]);
      }
    } catch (_) {
      if (mounted) setState(() => _Issue = '设备未保存，请检查安全存储并重新配对。');
    } finally {
      if (mounted) setState(() => _Busy = false);
    }
  }

  /// 一键直达大厂级动态贴合扫码页；扫到码后自动完成配对，也可在右上角切换手动输入。
  Future<void> _ScanAndAdd() async {
    if (_Busy || _Identity == null) return;
    final Result = await Navigator.push<QrScanResult>(
      context,
      ColorOsPageRoute((_) => const QrScannerPage(AllowManualSwitch: true)),
    );
    if (!mounted || Result == null) return;
    if (Result.SwitchToManual) {
      await _Add();
      return;
    }
    if (Result.Code != null) {
      await _Add(null, Result.Code);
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

  Future<void> _SelectLanHost(DiscoveredLanHost Host) async {
    final Existing =
        _Devices.where((D) => D.Fingerprint == Host.Fingerprint).firstOrNull;
    if (Existing != null) {
      final Updated = PairedDevice(
        Host.Name.isNotEmpty ? Host.Name : Existing.Name,
        Host.Address,
        Host.Port,
        Existing.Fingerprint,
        Relay: Existing.Relay,
        HasLan: true,
        AccountLanSecret: _AccountSecret ?? Existing.AccountLanSecret,
      );
      if (Updated.Address != Existing.Address ||
          Updated.Port != Existing.Port ||
          !Existing.HasLan ||
          Updated.Name != Existing.Name) {
        await _Save([
          Updated,
          ..._Devices.where((Other) => Other.Fingerprint != Updated.Fingerprint),
        ]);
      }
      _Open(Updated, '桌面');
      return;
    }
    if (Host.MatchesAccount(_AccountTag) && _AccountSecret != null) {
      HapticCue.Confirm();
      final Peer = PairedDevice(
        Host.Name,
        Host.Address,
        Host.Port,
        Host.Fingerprint,
        HasLan: true,
        AccountLanSecret: _AccountSecret,
      );
      await _Save([Peer, ..._Devices]);
      _Directory.SetOnline(Peer.Fingerprint, true);
      _Open(Peer, '桌面');
      return;
    }
    // 方案 2：主机显式开启了「信任当前局域网免批准直连」，无需账号与配对码直接连接，无需电脑端同意
    if (Host.TrustedLanDirect) {
      HapticCue.Confirm();
      final Peer = PairedDevice(
        Host.Name,
        Host.Address,
        Host.Port,
        Host.Fingerprint,
        HasLan: true,
      );
      await _Save([Peer, ..._Devices]);
      _Directory.SetOnline(Peer.Fingerprint, true);
      _Open(Peer, '桌面');
      return;
    }
    await _ShowLanConnectSheet(Host);
  }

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
            child: Column(
              mainAxisSize: MainAxisSize.min,
              crossAxisAlignment: CrossAxisAlignment.stretch,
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
    setState(() => _Busy = true);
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
          _Devices.where((Other) => Other.Fingerprint != Peer.Fingerprint).toList(),
        );
        await _Directory.RemoveDevice(Peer.Fingerprint);
        await _Tasks.PurgeDevice(Peer.Fingerprint);
        if (_RecentPeer == Peer.Fingerprint && mounted) {
          setState(() {
            _DetailPage = null;
            _RecentPeer = null;
            _RecentTask = null;
          });
          await _Store.Write('recent', '{}');
        }
        await _Store.UpdateMap('terminals', (All) => All.remove(Peer.Fingerprint));
        return true;
      }
      return false;
    } catch (_) {
      if (mounted) setState(() => _Issue = '无法保存设备变更。');
      return false;
    } finally {
      if (mounted) setState(() => _Busy = false);
    }
  }

  /// 启动及恢复前台后静默探测在线状态并拉取受控主机真实桌面缩略图（不打断界面操作）。
  Future<void> _ProbeDevicesSilently() async {
    final Identity = _Identity;
    if (_ProbingBackground || Identity == null || _Devices.isEmpty) return;
    if (Identity.Certificate == 'fixture') return;
    _ProbingBackground = true;
    final Next = {..._Directory.Labels};
    try {
      for (var I = 0; I < _Devices.length; I += 3) {
        var BatchChanged = false;
        await Future.wait(
          _Devices.skip(I).take(3).map((Peer) async {
            final Armed = _WithAccountSecret(Peer);
            final BeforeStatus = _Directory.Status[Peer.Fingerprint];
            if (await _Directory.Probe(Armed, Identity)) {
              Next[Peer.Fingerprint] = _Directory.For(Peer).SeenNow();
              final Results = await Future.wait<Object?>([
                _Directory.FetchThumbnail(Armed, Identity),
                _Directory.FetchHostSpecs(Armed, Identity),
              ]);
              if (Results[0] != null || Results[1] != null) {
                BatchChanged = true;
              }
            }
            if (_Directory.Status[Peer.Fingerprint] != BeforeStatus) {
              BatchChanged = true;
            }
          }),
        );
        if (!mounted) return;
        if (BatchChanged) setState(() {});
      }
      await _Directory.Save(Next);
    } catch (_) {
    } finally {
      _ProbingBackground = false;
    }
  }

  /// 前台每 3 秒轻量 TCP 探活，毫秒级同步所有已配对电脑的真实在线/离线状态（彻底解决状态滞后与不更新）。
  Future<void> _QuickStatusSweep() async {
    final Identity = _Identity;
    if (_SweepingStatus || !_AppForeground || _Devices.isEmpty) return;
    if (Identity?.Certificate == 'fixture') return;
    _SweepingStatus = true;
    try {
      final Snapshot = List<PairedDevice>.of(_Devices);
      var AnyChanged = false;
      final NewlyOnline = <PairedDevice>[];
      await Future.wait(
        Snapshot.map((Peer) async {
          final ActiveBeacon = Peer.LanEndpointKey.isEmpty
              ? null
              : _LatestLanHosts[Peer.LanEndpointKey];
          // 若同 IP:Port 的局域网信标已是另一台设备/新证书，禁止纯 TCP 探活把旧记录反复置回「在线」导致列表狂闪
          if (ActiveBeacon != null &&
              ActiveBeacon.Fingerprint != Peer.Fingerprint) {
            if (_Directory.SetOnline(Peer.Fingerprint, false)) {
              AnyChanged = true;
            }
            return;
          }
          // 若 TLS 核验已明确返回身份不匹配或未授权，禁止纯 TCP 探活覆盖状态
          if (_Directory.HasVerifiedError(Peer.Fingerprint)) {
            return;
          }
          final WasOnline = _Directory.Status[Peer.Fingerprint] == '在线';
          // 纯中继或已通过中继在线的设备不参与局域网 TCP 判离线，避免每 3 秒被误刷离线
          if (!Peer.HasLan) {
            return;
          }
          var Reachable = await _Directory.QuickPingLan(Peer);
          if (!Reachable && Peer.Relay != null && WasOnline) {
            return;
          }
          if (_Directory.SetOnline(Peer.Fingerprint, Reachable)) {
            AnyChanged = true;
            if (Reachable) NewlyOnline.add(Peer);
          }
        }),
      );
      if (AnyChanged && mounted) {
        setState(() {});
      }
      if (Identity != null && NewlyOnline.isNotEmpty) {
        for (final Peer in NewlyOnline) {
          final Armed = _WithAccountSecret(Peer);
          if (!_Directory.Thumbnails.containsKey(Peer.Fingerprint)) {
            unawaited(
              _Directory.FetchThumbnail(Armed, Identity).then((Bytes) {
                if (Bytes != null && mounted) setState(() {});
              }),
            );
          }
          if (!_Directory.HostSpecs.containsKey(Peer.Fingerprint)) {
            unawaited(
              _Directory.FetchHostSpecs(Armed, Identity).then((Specs) {
                if (Specs != null && mounted) setState(() {});
              }),
            );
          }
        }
      }
    } catch (_) {
    } finally {
      _SweepingStatus = false;
    }
  }

  void _OnLanHostsChanged(List<DiscoveredLanHost> Hosts) {
    if (!mounted) return;
    _LatestLanHosts
      ..clear()
      ..addEntries(
        Hosts.where((H) => H.Address.isNotEmpty && H.Port > 0).map(
          (H) => MapEntry('${H.Address.trim().toLowerCase()}:${H.Port}', H),
        ),
      );
    var Changed = false;
    final Identity = _Identity;
    final CurrentSet = <String>{for (final H in Hosts) H.Fingerprint};
    final Disappeared = _LastLanFingerprints.difference(CurrentSet);
    _LastLanFingerprints = CurrentSet;
    var UpdatedList = List<PairedDevice>.of(_Devices);
    var ListDirty = false;

    for (final Host in Hosts) {
      final HostKey = '${Host.Address.trim().toLowerCase()}:${Host.Port}';
      var MatchedIdx = UpdatedList.indexWhere(
        (D) => D.Fingerprint == Host.Fingerprint,
      );
      if (MatchedIdx < 0 && HostKey.isNotEmpty) {
        // 同 IP:Port 主机重装/换证书后，若符合同账号或可信局域网免批准，直接就地更新指纹，杜绝重复卡片
        final SameLanIdx = UpdatedList.indexWhere(
          (D) => D.LanEndpointKey == HostKey,
        );
        if (SameLanIdx >= 0 &&
            (Host.TrustedLanDirect ||
                (Host.MatchesAccount(_AccountTag) && _AccountSecret != null))) {
          final Old = UpdatedList[SameLanIdx];
          UpdatedList[SameLanIdx] = PairedDevice(
            Host.Name.isNotEmpty ? Host.Name : Old.Name,
            Host.Address,
            Host.Port,
            Host.Fingerprint,
            Relay: Old.Relay,
            HasLan: true,
            AccountLanSecret: _AccountSecret ?? Old.AccountLanSecret,
          );
          _Directory.SetOnline(Old.Fingerprint, false);
          MatchedIdx = SameLanIdx;
          ListDirty = true;
          Changed = true;
        } else if (SameLanIdx >= 0) {
          // 同 IP:Port 上已是不同指纹且未免批准，将旧记录标记为离线避免假在线
          if (_Directory.SetOnline(UpdatedList[SameLanIdx].Fingerprint, false)) {
            Changed = true;
          }
        }
      }
      if (MatchedIdx >= 0) {
        var Matched = UpdatedList[MatchedIdx];
        if (Matched.Address != Host.Address ||
            Matched.Port != Host.Port ||
            !Matched.HasLan ||
            (Host.Name.isNotEmpty && Matched.Name != Host.Name)) {
          Matched = PairedDevice(
            Host.Name.isNotEmpty ? Host.Name : Matched.Name,
            Host.Address,
            Host.Port,
            Matched.Fingerprint,
            Relay: Matched.Relay,
            HasLan: true,
            AccountLanSecret: Matched.AccountLanSecret,
          );
          UpdatedList[MatchedIdx] = Matched;
          ListDirty = true;
        }
        if (_Directory.SetOnline(Matched.Fingerprint, true)) {
          Changed = true;
        }
        if (Identity != null && Identity.Certificate != 'fixture') {
          final LivePeer = _WithAccountSecret(Matched);
          if (!_Directory.Thumbnails.containsKey(Matched.Fingerprint)) {
            unawaited(
              _Directory.FetchThumbnail(LivePeer, Identity).then((Bytes) {
                if (Bytes != null && mounted) setState(() {});
              }),
            );
          }
          if (!_Directory.HostSpecs.containsKey(Matched.Fingerprint)) {
            unawaited(
              _Directory.FetchHostSpecs(LivePeer, Identity).then((Specs) {
                if (Specs != null && mounted) setState(() {});
              }),
            );
          }
        }
      }
    }
    if (ListDirty) {
      unawaited(_Save(UpdatedList));
    } else if (Changed && mounted) {
      setState(() {});
    }
    // 有已配对主机从局域网信标消失时立刻发起一次极速 TCP 探活，瞬间切换为离线态
    if (Disappeared.isNotEmpty) {
      unawaited(_QuickStatusSweep());
    }
  }

  Future<void> _Refresh() async {
    if (_Busy || _Identity == null) return;
    setState(() => _Busy = true);
    final Next = {..._Directory.Labels};
    try {
      for (var I = 0; I < _Devices.length; I += 3) {
        await Future.wait(
          _Devices.skip(I).take(3).map((Peer) async {
            final Armed = _WithAccountSecret(Peer);
            if (await _Directory.Probe(Armed, _Identity!)) {
              Next[Peer.Fingerprint] = _Directory.For(Peer).SeenNow();
              await Future.wait([
                _Directory.FetchThumbnail(Armed, _Identity!),
                _Directory.FetchHostSpecs(Armed, _Identity!),
              ]);
            }
          }),
        );
        if (!mounted) return;
        setState(() {});
      }
      await _Directory.Save(Next);
    } catch (_) {
      if (mounted) setState(() => _Issue = '无法刷新设备状态。');
    } finally {
      if (mounted) setState(() => _Busy = false);
    }
  }

  Future<DeviceLabels?> _Labels(PairedDevice Peer) async {
    if (_Busy) return null;
    setState(() => _Busy = true);
    try {
      final Value = await EditDeviceLabels(context, Peer, _Directory.For(Peer));
      if (Value != null && mounted) {
        await _Directory.Save({..._Directory.Labels, Peer.Fingerprint: Value});
        setState(() {});
        return Value;
      }
      return null;
    } catch (_) {
      if (mounted) setState(() => _Issue = '设备分组未保存。');
      return null;
    } finally {
      if (mounted) setState(() => _Busy = false);
    }
  }

  Future<void> _WakeHost(PairedDevice Peer) async {
    final Mac = _Directory.For(Peer).MacAddress;
    if (Mac.isEmpty) {
      setState(() => _Issue = '${Peer.Name} 尚未登记 MAC 地址，请在「编辑分组与 MAC」中补充。');
      return;
    }
    final Sent = await WakeOnLanSender.Send(Mac);
    if (!mounted) return;
    setState(
      () => _Issue = Sent
          ? '已向 ${Peer.Name} ($Mac) 发送局域网唤醒包。'
          : '唤醒包发送失败，请核对局域网与 MAC 格式。',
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

  /// 远程协助真实连接逻辑：支持 LR1/LR2 添加码、8 位中继码或匹配已配对主机 IP/名称直接进入远控。
  Future<void> _SubmitAssist() async {
    if (_AssistBusy || _Identity == null) return;
    final Input = _AssistCode.text.trim();
    if (Input.isEmpty) {
      HapticCue.ErrorReject();
      setState(() => _Issue = '请输入对方电脑生成的添加码、8 位中继码或主机 IP。');
      return;
    }
    const Mode = '桌面';

    // 1. 直接匹配已配对主机的 IP 或名称
    final Matched = _Devices.where(
      (D) =>
          D.Address.toLowerCase() == Input.toLowerCase() ||
          D.Name.toLowerCase() == Input.toLowerCase(),
    ).firstOrNull;
    if (Matched != null) {
      HapticCue.Grab();
      _Open(Matched, Mode);
      return;
    }

    // 2. 真实执行 LR1/LR2 添加码或 8 位中继码配对并立即进入远控
    setState(() {
      _AssistBusy = true;
      _Issue = '正在核验对方设备并建立安全连接…';
    });
    _AssistAttempt?.Cancel();
    final Attempt = _AssistAttempt = MobilePairing();
    try {
      void UpdateStatus(String Msg) {
        if (mounted) setState(() => _Issue = Msg);
      }

      late final PairedDevice Peer;
      if (RegExp(r'^\d{8}$').hasMatch(Input)) {
        if (_Relay == null) {
          throw const MobileIssue('使用 8 位中继码前，请先在「我的 → 自建中继服务」登记中继。');
        }
        Peer = await Attempt.Redeem(Input, _Relay!, _Identity!, UpdateStatus);
      } else if (Input.startsWith('LR1:') || Input.startsWith('LR2:')) {
        final Code = LanPairCode.Parse(Input);
        Peer = await Attempt.Pair(
          Code,
          _Identity!,
          UpdateStatus,
          Relay: _Relay,
        );
      } else {
        throw const MobileIssue(
          '未找到该已配对设备。请在电脑端「本机接收」复制完整添加码（LR1:/LR2: 或 8 位码）或点击扫码。',
        );
      }

      if (!mounted) return;
      final Merged = Peer.Merge(
        _Devices.where((Other) => Other.Fingerprint == Peer.Fingerprint)
            .firstOrNull,
      );
      await _Save([
        Merged,
        ..._Devices.where((Other) => Other.Fingerprint != Peer.Fingerprint),
      ]);
      _AssistCode.clear();
      HapticCue.Grab();
      _Open(Merged, Mode);
    } catch (Error) {
      HapticCue.ErrorReject();
      if (mounted) setState(() => _Issue = ConnectionMessage(Error));
    } finally {
      if (identical(_AssistAttempt, Attempt)) _AssistAttempt = null;
      if (mounted) setState(() => _AssistBusy = false);
    }
  }

  void _ConnectRecent() {
    final Recent = _RecentPeer == null
        ? _Devices.firstOrNull
        : _Devices.where((D) => D.Fingerprint == _RecentPeer).firstOrNull ??
            _Devices.firstOrNull;
    if (Recent == null) {
      setState(() => _Issue = '暂无最近连接记录，请先添加或扫码配对电脑。');
      return;
    }
    HapticCue.Grab();
    _Open(Recent, _RecentTask ?? '桌面');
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
            duration: _DrawerDragDx > 0
                ? Duration.zero
                : const Duration(milliseconds: 240),
            curve: const Cubic(0.22, 1.0, 0.36, 1.0),
            child: GestureDetector(
              behavior: HitTestBehavior.opaque,
              onTap: () => setState(() {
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
                setState(() {
                  _DrawerDragDx = (_DrawerDragDx + Details.delta.dx)
                      .clamp(0.0, DrawerWidth);
                });
              },
              onHorizontalDragEnd: (Details) {
                if (!Open) return;
                final Velocity = Details.velocity.pixelsPerSecond.dx;
                if (_DrawerDragDx > DrawerWidth * 0.28 || Velocity > 420) {
                  HapticCue.Detent();
                  setState(() {
                    _InspectedPeerFingerprint = null;
                    _DrawerDragDx = 0.0;
                  });
                } else {
                  setState(() => _DrawerDragDx = 0.0);
                }
              },
              onHorizontalDragCancel: () {
                if (_DrawerDragDx != 0.0) {
                  setState(() => _DrawerDragDx = 0.0);
                }
              },
              child: AnimatedSlide(
                offset: Open
                    ? Offset(DragFraction, 0.0)
                    : const Offset(1.06, 0.0),
                duration: _DrawerDragDx > 0
                    ? Duration.zero
                    : const Duration(milliseconds: 280),
                curve: const Cubic(0.22, 1.0, 0.36, 1.0),
                onEnd: () {
                  if (!Open && _LastInspectedPeer != null && mounted) {
                    setState(() => _LastInspectedPeer = null);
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
                                      if (mounted) {
                                        setState(() {
                                          _InspectedPeerFingerprint = null;
                                          _DrawerDragDx = 0.0;
                                        });
                                      }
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

  // ================= TAB 1：我的设备（手机横向分栏卡片 / 平板方案 A 大壁纸多列画廊） =================
  Widget _DevicesTab(
    BuildContext Context, {
    bool IsGrid = false,
    bool IsWide = false,
  }) {
    final Dark = Theme.of(Context).brightness == Brightness.dark;
    final Accent = ColorOsPalette.Accent(Dark);
    final Surface = ColorOsPalette.Surface(Dark);
    final Muted = ColorOsPalette.Muted(Dark);
    final Ink = ColorOsPalette.Ink(Dark);
    final HorizontalPad = IsWide ? 28.0 : (IsGrid ? 22.0 : 16.0);
    final BottomPad = IsWide ? 36.0 : 112.0;

    final Filtered = _Devices.where(
      (Peer) => _Directory.For(Peer).Matches(
        _Query,
        Peer,
        _Directory.Status[Peer.Fingerprint] ?? '',
      ),
    ).toList();
    final ShowSearch = _Devices.length >= 4 || _Query.isNotEmpty;

    final EmptyHero = Container(
      padding: EdgeInsets.symmetric(
        horizontal: IsGrid ? 32 : 24,
        vertical: IsGrid ? 40 : 34,
      ),
      decoration: BoxDecoration(
        color: Surface,
        borderRadius: BorderRadius.circular(22),
        border: Border.all(
          color: Dark
              ? Colors.white.withValues(alpha: 0.06)
              : Colors.black.withValues(alpha: 0.04),
          width: 0.7,
        ),
        boxShadow: [
          BoxShadow(
            color: Colors.black.withValues(alpha: Dark ? 0.20 : 0.04),
            blurRadius: 20,
            spreadRadius: -4,
            offset: const Offset(0, 8),
          ),
        ],
      ),
      child: Column(
        children: [
          Container(
            width: 58,
            height: 58,
            decoration: BoxDecoration(
              color: Accent.withValues(alpha: 0.12),
              borderRadius: BorderRadius.circular(18),
            ),
            child: Icon(
              Icons.desktop_windows_rounded,
              color: Accent,
              size: 29,
            ),
          ),
          const SizedBox(height: 14),
          Text(
            _Query.isEmpty ? '暂无已配对电脑' : '没有匹配的设备',
            style: TextStyle(
              fontSize: 16.5,
              fontWeight: FontWeight.w700,
              color: Ink,
            ),
          ),
          const SizedBox(height: 6),
          Text(
            _Query.isEmpty
                ? '扫码输入电脑端添加码，或登录同账号在局域网内自动发现。'
                : '试试其他设备名或 IPv4 地址。',
            textAlign: TextAlign.center,
            style: TextStyle(fontSize: 13.5, color: Muted, height: 1.45),
          ),
          if (_Query.isEmpty) ...[
            const SizedBox(height: 20),
            Row(
              mainAxisSize: MainAxisSize.min,
              children: [
                FilledButton(
                  onPressed: _Busy ? null : _Add,
                  child: const Text('添加电脑'),
                ),
                if (IsGrid) ...[
                  const SizedBox(width: 10),
                  OutlinedButton.icon(
                    onPressed: _Busy ? null : _ScanAndAdd,
                    icon: const Icon(Icons.qr_code_scanner_rounded, size: 17),
                    label: const Text('扫码配对'),
                  ),
                ],
              ],
            ),
          ],
        ],
      ),
    );

    final DiscoverySection = NearbyDevices(
      (Id) => unawaited(_Add(Id)),
      LocalAccountTag: _AccountTag,
      PairedFingerprints: {
        for (final D in _Devices) D.Fingerprint,
      },
      OnSelectLanHost: (Host) => unawaited(_SelectLanHost(Host)),
      OnHostsChanged: _OnLanHostsChanged,
      IsGrid: IsGrid,
      HasPairedDevices: Filtered.isNotEmpty,
    );

    return SafeArea(
      left: !IsWide,
      bottom: false,
      child: Column(
        children: [
          // 顶栏：大标题 +（平板内联搜索）+ 紧凑添加按钮
          Padding(
            padding: EdgeInsets.fromLTRB(
              HorizontalPad + (IsGrid ? 2 : 4),
              IsWide ? 18 : 14,
              HorizontalPad,
              10,
            ),
            child: Row(
              children: [
                Text(
                  '可控设备',
                  style: TextStyle(
                    fontSize: IsWide ? 28 : 26,
                    fontWeight: FontWeight.w700,
                    color: Ink,
                    letterSpacing: -0.4,
                  ),
                ),
                const Spacer(),
                if (IsWide && ShowSearch) ...[
                  SizedBox(
                    width: 248,
                    height: 38,
                    child: TextField(
                      onChanged: (V) => setState(() => _Query = V.trim()),
                      style: TextStyle(fontSize: 13.5, color: Ink),
                      decoration: InputDecoration(
                        hintText: '搜索设备、地址或负责人',
                        hintStyle: TextStyle(fontSize: 13, color: Muted),
                        prefixIcon: Padding(
                          padding: const EdgeInsets.all(10),
                          child: ColorOsIcon(
                            ColorOsGlyph.Search,
                            ColorValue: Muted,
                            Size: 16,
                          ),
                        ),
                        filled: true,
                        fillColor: Surface.withValues(alpha: Dark ? 0.88 : 0.92),
                        contentPadding: const EdgeInsets.symmetric(
                          horizontal: 12,
                          vertical: 8,
                        ),
                        border: OutlineInputBorder(
                          borderRadius: BorderRadius.circular(999),
                          borderSide: BorderSide.none,
                        ),
                        enabledBorder: OutlineInputBorder(
                          borderRadius: BorderRadius.circular(999),
                          borderSide: BorderSide(
                            color: Dark
                                ? Colors.white.withValues(alpha: 0.08)
                                : Colors.black.withValues(alpha: 0.06),
                            width: 0.75,
                          ),
                        ),
                        focusedBorder: OutlineInputBorder(
                          borderRadius: BorderRadius.circular(999),
                          borderSide: BorderSide(color: Accent, width: 1.2),
                        ),
                      ),
                    ),
                  ),
                  const SizedBox(width: 10),
                ],
                SpringPressable(
                  OnTap: _Busy ? null : _Add,
                  PressedScale: 0.95,
                  BorderRadiusValue: 999,
                  Child: Container(
                    padding: EdgeInsets.symmetric(
                      horizontal: IsWide ? 13 : 10.5,
                      vertical: IsWide ? 7.5 : 5.5,
                    ),
                    decoration: BoxDecoration(
                      color: Surface.withValues(alpha: Dark ? 0.90 : 0.94),
                      borderRadius: BorderRadius.circular(999),
                      border: Border.all(
                        color: Dark
                            ? Colors.white.withValues(alpha: 0.08)
                            : Colors.black.withValues(alpha: 0.06),
                        width: 0.75,
                      ),
                      boxShadow: [
                        BoxShadow(
                          color: Colors.black.withValues(
                            alpha: Dark ? 0.16 : 0.035,
                          ),
                          blurRadius: 8,
                          offset: const Offset(0, 2),
                        ),
                      ],
                    ),
                    child: Row(
                      mainAxisSize: MainAxisSize.min,
                      children: [
                        ColorOsIcon(
                          ColorOsGlyph.Add,
                          ColorValue: Accent,
                          Size: IsWide ? 14 : 13,
                          Filled: false,
                        ),
                        const SizedBox(width: 4.5),
                        Text(
                          '添加设备',
                          style: TextStyle(
                            fontSize: IsWide ? 13 : 12,
                            fontWeight: FontWeight.w600,
                            color: Ink,
                          ),
                        ),
                      ],
                    ),
                  ),
                ),
              ],
            ),
          ),

          Expanded(
            child: RefreshIndicator(
              onRefresh: _Refresh,
              child: ListView(
                physics: const AlwaysScrollableScrollPhysics(),
                padding: EdgeInsets.fromLTRB(
                  HorizontalPad,
                  4,
                  HorizontalPad,
                  BottomPad,
                ),
                children: [
                  if (_Issue != null) ...[
                    _NoticeBanner(Context, Accent),
                    const SizedBox(height: 10),
                  ],

                  if (!IsWide && ShowSearch) ...[
                    TextField(
                      onChanged: (V) => setState(() => _Query = V.trim()),
                      decoration: InputDecoration(
                        hintText: '搜索设备、地址或负责人',
                        prefixIcon: Padding(
                          padding: const EdgeInsets.all(13),
                          child: ColorOsIcon(
                            ColorOsGlyph.Search,
                            ColorValue: Muted,
                            Size: 18,
                          ),
                        ),
                        filled: true,
                        fillColor: Surface,
                        contentPadding: const EdgeInsets.symmetric(
                          horizontal: 14,
                          vertical: 12,
                        ),
                        border: OutlineInputBorder(
                          borderRadius: BorderRadius.circular(12),
                          borderSide: BorderSide.none,
                        ),
                      ),
                    ),
                    const SizedBox(height: 14),
                  ],

                  if (!_InitialLoaded) ...[
                    const SizedBox(height: 12),
                  ] else if (Filtered.isNotEmpty) ...[
                    // 按真实在线状态分为「在线设备」与「离线设备」
                    ...() {
                      final OnlineList = Filtered.where(
                        (P) => _Directory.Status[P.Fingerprint] == '在线',
                      ).toList();
                      final OfflineList = Filtered.where(
                        (P) => _Directory.Status[P.Fingerprint] != '在线',
                      ).toList();
                      return [
                        if (OnlineList.isNotEmpty) ...[
                          _GroupHeader(
                            Title: '在线设备 ${OnlineList.length}',
                            Expanded: _OnlineExpanded,
                            Muted: Muted,
                            DotColor: const Color(0xFF22C55E),
                            OnTap: () => setState(
                              () => _OnlineExpanded = !_OnlineExpanded,
                            ),
                          ),
                          if (_OnlineExpanded)
                            if (IsGrid)
                              _BuildTabletDeviceGrid(Context, OnlineList)
                            else
                              for (final Peer in OnlineList)
                                Padding(
                                  key: ValueKey<String>(
                                    'online_${Peer.Fingerprint}',
                                  ),
                                  padding: const EdgeInsets.only(bottom: 12),
                                  child: _UuDeviceCard(Context, Peer),
                                ),
                        ],
                        if (OfflineList.isNotEmpty) ...[
                          if (OnlineList.isNotEmpty && IsGrid)
                            const SizedBox(height: 6),
                          _GroupHeader(
                            Title: '离线设备 ${OfflineList.length}',
                            Expanded: _OfflineExpanded,
                            Muted: Muted,
                            DotColor: const Color(0xFF94A3B8),
                            OnTap: () => setState(
                              () => _OfflineExpanded = !_OfflineExpanded,
                            ),
                          ),
                          if (_OfflineExpanded)
                            if (IsGrid)
                              _BuildTabletDeviceGrid(Context, OfflineList)
                            else
                              for (final Peer in OfflineList)
                                Padding(
                                  key: ValueKey<String>(
                                    'offline_${Peer.Fingerprint}',
                                  ),
                                  padding: const EdgeInsets.only(bottom: 12),
                                  child: _UuDeviceCard(Context, Peer),
                                ),
                        ],
                      ];
                    }(),
                    const SizedBox(height: 6),
                    DiscoverySection,
                  ] else if (IsGrid) ...[
                    // 平板空态居中平衡排版：上方居中空态卡片，下方直接衔接画廊对齐的局域网发现网格
                    SizedBox(height: IsWide ? 24 : 14),
                    Center(
                      child: ConstrainedBox(
                        constraints: const BoxConstraints(maxWidth: 540),
                        child: EmptyHero,
                      ),
                    ),
                    const SizedBox(height: 22),
                    DiscoverySection,
                  ] else ...[
                    EmptyHero,
                    const SizedBox(height: 14),
                    DiscoverySection,
                  ],
                ],
              ),
            ),
          ),
        ],
      ),
    );
  }

  /// 方案 A：平板 2~3 列大壁纸画廊网格（按可用宽度自适应列数，每行天然等高、无文字缩放裁切）。
  Widget _BuildTabletDeviceGrid(
    BuildContext Context,
    List<PairedDevice> Peers,
  ) =>
      LayoutBuilder(
        builder: (Context, Constraints) {
          final Columns = Constraints.maxWidth >= 900 ? 3 : 2;
          const Gap = 16.0;
          final Rows = (Peers.length + Columns - 1) ~/ Columns;
          return Column(
            children: [
              for (var R = 0; R < Rows; ++R) ...[
                if (R > 0) const SizedBox(height: Gap),
                Row(
                  crossAxisAlignment: CrossAxisAlignment.start,
                  children: [
                    for (var C = 0; C < Columns; ++C) ...[
                      if (C > 0) const SizedBox(width: Gap),
                      Expanded(
                        child: (R * Columns + C) < Peers.length
                            ? KeyedSubtree(
                                key: ValueKey<String>(
                                  Peers[R * Columns + C].Fingerprint,
                                ),
                                child: _TabletDeviceCard(
                                  Context,
                                  Peers[R * Columns + C],
                                ),
                              )
                            : const SizedBox.shrink(),
                      ),
                    ],
                  ],
                ),
              ],
              const SizedBox(height: 12),
            ],
          );
        },
      );

  /// 方案 A 平板大壁纸画廊设备卡片：
  /// 上半 16:9.5 全贴边桌面壁纸（点击直接全屏远控），下半克制信息条（点击滑出右侧详情抽屉）。
  Widget _TabletDeviceCard(BuildContext Context, PairedDevice Peer) {
    final Dark = Theme.of(Context).brightness == Brightness.dark;
    final Surface = ColorOsPalette.Surface(Dark);
    final Subtle = ColorOsPalette.SurfaceSubtle(Dark);
    final Ink = ColorOsPalette.Ink(Dark);
    final Muted = ColorOsPalette.Muted(Dark);
    final Accent = ColorOsPalette.Accent(Dark);
    final Online = _Directory.Status[Peer.Fingerprint] == '在线';
    final Selected = _InspectedPeerFingerprint == Peer.Fingerprint;
    final Meta = _Directory.For(Peer);
    final StatusColor = Online
        ? const Color(0xFF22C55E)
        : (Dark ? const Color(0xFF94A3B8) : const Color(0xFF94A3B8));
    final Thumb = _Directory.Thumbnails[Peer.Fingerprint];
    final CardRadius = BorderRadius.circular(20);

    Widget Wallpaper = Thumb != null
        ? Image.memory(
            Thumb,
            fit: BoxFit.cover,
            width: double.infinity,
            height: double.infinity,
            gaplessPlayback: true,
          )
        : CustomPaint(
            painter: _UuWallpaperPainter(Dark: Dark, Online: Online),
            child: const SizedBox.expand(),
          );
    if (!Online && Thumb != null) {
      Wallpaper = ColorFiltered(
        colorFilter: const ColorFilter.matrix(<double>[
          0.26, 0.50, 0.08, 0, -14,
          0.26, 0.50, 0.08, 0, -14,
          0.26, 0.50, 0.08, 0, -14,
          0, 0, 0, 1, 0,
        ]),
        child: Wallpaper,
      );
    }

    return TactilePressFrame(
      PressedScale: 0.974,
      BorderRadiusValue: 20,
      Child: DecoratedBox(
        decoration: BoxDecoration(
          borderRadius: CardRadius,
          boxShadow: [
            BoxShadow(
              color: Selected
                  ? Accent.withValues(alpha: Dark ? 0.24 : 0.16)
                  : Colors.black.withValues(alpha: Dark ? 0.24 : 0.055),
              blurRadius: Selected ? 22 : 18,
              spreadRadius: -3,
              offset: const Offset(0, 7),
            ),
          ],
        ),
        child: ClipRRect(
          borderRadius: CardRadius,
          clipBehavior: Clip.antiAlias,
          child: DecoratedBox(
            position: DecorationPosition.foreground,
            decoration: BoxDecoration(
              borderRadius: CardRadius,
              border: Border.all(
                color: Selected
                    ? Accent.withValues(alpha: 0.72)
                    : (Dark
                          ? Colors.white.withValues(alpha: 0.08)
                          : Colors.black.withValues(alpha: 0.055)),
                width: Selected ? 1.4 : 0.7,
              ),
            ),
            child: Column(
              crossAxisAlignment: CrossAxisAlignment.stretch,
              children: [
                // 上半：16:9.5 实时桌面壁纸（点击直接全屏远控）
                GestureDetector(
                  onTap: () {
                    HapticCue.Confirm();
                    _Open(Peer, '桌面');
                  },
                  child: AspectRatio(
                    aspectRatio: 16 / 9.5,
                    child: Stack(
                      fit: StackFit.expand,
                      children: [
                        const ColoredBox(color: Color(0xFF0F172A)),
                        Wallpaper,
                        // 顶部/底部轻微压暗，确保胶囊与播放标在任意壁纸下清晰
                        const DecoratedBox(
                          decoration: BoxDecoration(
                            gradient: LinearGradient(
                              begin: Alignment.topCenter,
                              end: Alignment.bottomCenter,
                              stops: [0.0, 0.45, 1.0],
                              colors: [
                                Color(0x28000000),
                                Color(0x00000000),
                                Color(0x3D000000),
                              ],
                            ),
                          ),
                        ),
                        // 左上角在线状态胶囊
                        Positioned(
                          left: 11,
                          top: 10,
                          child: Container(
                            padding: const EdgeInsets.symmetric(
                              horizontal: 8.5,
                              vertical: 3.5,
                            ),
                            decoration: BoxDecoration(
                              color: Colors.black.withValues(alpha: 0.48),
                              borderRadius: BorderRadius.circular(999),
                              border: Border.all(
                                color: Colors.white.withValues(alpha: 0.16),
                                width: 0.6,
                              ),
                            ),
                            child: Row(
                              mainAxisSize: MainAxisSize.min,
                              children: [
                                Container(
                                  width: 6,
                                  height: 6,
                                  decoration: BoxDecoration(
                                    shape: BoxShape.circle,
                                    color: StatusColor,
                                    boxShadow: Online
                                        ? [
                                            BoxShadow(
                                              color: StatusColor.withValues(
                                                alpha: 0.65,
                                              ),
                                              blurRadius: 5,
                                            ),
                                          ]
                                        : null,
                                  ),
                                ),
                                const SizedBox(width: 5),
                                Text(
                                  Online ? '在线' : '离线',
                                  style: const TextStyle(
                                    fontSize: 11,
                                    fontWeight: FontWeight.w600,
                                    color: Colors.white,
                                    height: 1.1,
                                  ),
                                ),
                              ],
                            ),
                          ),
                        ),
                        // 右下角一键连接轻意符
                        if (Online)
                          Positioned(
                            right: 10,
                            bottom: 10,
                            child: Container(
                              width: 32,
                              height: 32,
                              decoration: BoxDecoration(
                                shape: BoxShape.circle,
                                color: Colors.black.withValues(alpha: 0.46),
                                border: Border.all(
                                  color: Colors.white.withValues(alpha: 0.22),
                                  width: 0.7,
                                ),
                              ),
                              child: const Icon(
                                Icons.play_arrow_rounded,
                                color: Colors.white,
                                size: 19,
                              ),
                            ),
                          ),
                      ],
                    ),
                  ),
                ),
                // 下半：克制设备信息条（点击滑出右侧详情抽屉）
                Material(
                  color: Surface,
                  child: InkWell(
                    onTap: () => unawaited(
                      _OpenDeviceDetail(Peer, TabletDrawer: true),
                    ),
                    child: Padding(
                      padding: const EdgeInsets.fromLTRB(14, 11, 11, 12),
                      child: Row(
                        children: [
                          Expanded(
                            child: Column(
                              crossAxisAlignment: CrossAxisAlignment.start,
                              mainAxisSize: MainAxisSize.min,
                              children: [
                                Text(
                                  Peer.Name,
                                  maxLines: 1,
                                  overflow: TextOverflow.ellipsis,
                                  style: TextStyle(
                                    fontSize: 15.5,
                                    fontWeight: FontWeight.w600,
                                    color: Online
                                        ? Ink
                                        : Ink.withValues(alpha: 0.62),
                                  ),
                                ),
                                const SizedBox(height: 4),
                                Row(
                                  children: [
                                    Container(
                                      width: 15,
                                      height: 15,
                                      decoration: BoxDecoration(
                                        color: Online
                                            ? Accent
                                            : Muted.withValues(alpha: 0.42),
                                        borderRadius: BorderRadius.circular(4),
                                      ),
                                      child: const Icon(
                                        Icons.window_rounded,
                                        size: 10,
                                        color: Colors.white,
                                      ),
                                    ),
                                    const SizedBox(width: 6),
                                    Expanded(
                                      child: Text(
                                        Meta.Owner.isNotEmpty
                                            ? '${Peer.Address} · ${Meta.Owner}'
                                            : Peer.Address,
                                        maxLines: 1,
                                        overflow: TextOverflow.ellipsis,
                                        style: TextStyle(
                                          fontSize: 12,
                                          color: Muted,
                                          fontFeatures: const [
                                            FontFeature.tabularFigures(),
                                          ],
                                        ),
                                      ),
                                    ),
                                  ],
                                ),
                              ],
                            ),
                          ),
                          const SizedBox(width: 8),
                          Container(
                            width: 30,
                            height: 30,
                            decoration: BoxDecoration(
                              color: Selected
                                  ? Accent.withValues(alpha: Dark ? 0.22 : 0.12)
                                  : Subtle,
                              borderRadius: BorderRadius.circular(10),
                            ),
                            child: Center(
                              child: ColorOsIcon(
                                ColorOsGlyph.ChevronRight,
                                ColorValue: Selected ? Accent : Muted,
                                Size: 16,
                                Filled: false,
                              ),
                            ),
                          ),
                        ],
                      ),
                    ),
                  ),
                ),
              ],
            ),
          ),
        ),
      ),
    );
  }

  /// 网易 UU远程克制分栏设备卡片：
  /// 左侧紧凑壁纸缩略图（100dp 宽，离线自动去色变暗；在线高亮显示），右侧留出充裕空白与醒目在线状态胶囊。
  Widget _UuDeviceCard(BuildContext Context, PairedDevice Peer) {
    final Dark = Theme.of(Context).brightness == Brightness.dark;
    final Surface = ColorOsPalette.Surface(Dark);
    final Ink = ColorOsPalette.Ink(Dark);
    final Muted = ColorOsPalette.Muted(Dark);
    final Accent = ColorOsPalette.Accent(Dark);
    final Online = _Directory.Status[Peer.Fingerprint] == '在线';
    final Meta = _Directory.For(Peer);
    final StatusColor = Online
        ? (Dark ? const Color(0xFF34D399) : const Color(0xFF15803D))
        : (Dark ? const Color(0xFF94A3B8) : const Color(0xFF64748B));
    final StatusDot = Online
        ? const Color(0xFF22C55E)
        : (Dark ? const Color(0xFF64748B) : const Color(0xFF94A3B8));
    final StatusBg = Online
        ? (Dark ? const Color(0x2B22C55E) : const Color(0x1E16A34A))
        : (Dark ? const Color(0x2694A3B8) : const Color(0x1A64748B));
    final StatusBorder = Online
        ? (Dark ? const Color(0x5522C55E) : const Color(0x3D16A34A))
        : (Dark ? const Color(0x3394A3B8) : const Color(0x2964748B));

    final Thumb = _Directory.Thumbnails[Peer.Fingerprint];
    Widget WallpaperContent = Thumb != null
        ? Image.memory(
            Thumb,
            fit: BoxFit.cover,
            gaplessPlayback: true,
          )
        : CustomPaint(
            painter: _UuWallpaperPainter(
              Dark: Dark,
              Online: Online,
            ),
          );
    if (!Online) {
      // 离线态壁纸轻微去色变暗，与在线态形成一眼可辨的图底反差
      WallpaperContent = Opacity(
        opacity: 0.56,
        child: ColorFiltered(
          colorFilter: const ColorFilter.matrix(<double>[
            0.33, 0.33, 0.33, 0, 0,
            0.33, 0.33, 0.33, 0, 0,
            0.33, 0.33, 0.33, 0, 0,
            0, 0, 0, 1, 0,
          ]),
          child: WallpaperContent,
        ),
      );
    }

    return TactilePressFrame(
      PressedScale: 0.98,
      BorderRadiusValue: 20,
      Child: Container(
        decoration: BoxDecoration(
          color: Surface,
          borderRadius: BorderRadius.circular(20),
          border: Border.all(
            color: Online
                ? (Dark
                    ? const Color(0x3D22C55E)
                    : const Color(0x2E16A34A))
                : (Dark
                    ? Colors.white.withValues(alpha: 0.06)
                    : Colors.white.withValues(alpha: 0.92)),
            width: Online ? 1.0 : 0.85,
          ),
          boxShadow: [
            BoxShadow(
              color: Colors.black.withValues(alpha: Dark ? 0.24 : 0.045),
              blurRadius: 18,
              spreadRadius: -3,
              offset: const Offset(0, 6),
            ),
          ],
        ),
        clipBehavior: Clip.antiAlias,
        child: Material(
          color: Colors.transparent,
          child: SizedBox(
            height: 92,
            child: Row(
              crossAxisAlignment: CrossAxisAlignment.stretch,
              children: [
                // 左侧紧凑壁纸预览（100dp 宽，严格同心圆角 20 - 8 = 12，给右侧留足防误触空间）
                Padding(
                  padding: const EdgeInsets.fromLTRB(8, 8, 6, 8),
                  child: SizedBox(
                    width: 100,
                    child: GestureDetector(
                      behavior: HitTestBehavior.opaque,
                      onTap: () {
                        HapticCue.Confirm();
                        _Open(Peer, '桌面');
                      },
                      child: ClipRRect(
                        borderRadius: BorderRadius.circular(12),
                        child: DecoratedBox(
                          position: DecorationPosition.foreground,
                          decoration: BoxDecoration(
                            borderRadius: BorderRadius.circular(12),
                            border: Border.all(
                              color: Dark
                                  ? Colors.white.withValues(alpha: 0.10)
                                  : Colors.black.withValues(alpha: 0.06),
                              width: 0.6,
                            ),
                          ),
                          child: Stack(
                            fit: StackFit.expand,
                            children: [
                              WallpaperContent,
                              if (Online)
                                Positioned(
                                  right: 6,
                                  bottom: 6,
                                  child: Container(
                                    width: 24,
                                    height: 24,
                                    decoration: BoxDecoration(
                                      color: Colors.black.withValues(alpha: 0.48),
                                      shape: BoxShape.circle,
                                      border: Border.all(
                                        color: Colors.white.withValues(
                                          alpha: 0.35,
                                        ),
                                        width: 0.75,
                                      ),
                                    ),
                                    child: const Icon(
                                      Icons.play_arrow_rounded,
                                      size: 15,
                                      color: Colors.white,
                                    ),
                                  ),
                                ),
                            ],
                          ),
                        ),
                      ),
                    ),
                  ),
                ),
              // 右侧充裕信息区（近 70% 宽度）+ 醒目在线/离线状态胶囊
              Expanded(
                child: InkWell(
                  onTap: () => unawaited(_OpenDeviceDetail(Peer)),
                  child: Padding(
                    padding: const EdgeInsets.fromLTRB(12, 13, 14, 13),
                    child: Row(
                      children: [
                        Expanded(
                          child: Column(
                            mainAxisAlignment: MainAxisAlignment.center,
                            crossAxisAlignment: CrossAxisAlignment.start,
                            children: [
                              Row(
                                children: [
                                  Flexible(
                                    child: Text(
                                      Peer.Name,
                                      maxLines: 1,
                                      overflow: TextOverflow.ellipsis,
                                      style: TextStyle(
                                        fontSize: 16.5,
                                        fontWeight: FontWeight.w700,
                                        color: Online ? Ink : Muted,
                                        letterSpacing: -0.2,
                                      ),
                                    ),
                                  ),
                                  const SizedBox(width: 8),
                                  Container(
                                    padding: const EdgeInsets.symmetric(
                                      horizontal: 8,
                                      vertical: 2.5,
                                    ),
                                    decoration: BoxDecoration(
                                      color: StatusBg,
                                      borderRadius: BorderRadius.circular(999),
                                      border: Border.all(
                                        color: StatusBorder,
                                        width: 0.8,
                                      ),
                                    ),
                                    child: Row(
                                      mainAxisSize: MainAxisSize.min,
                                      children: [
                                        Container(
                                          width: 6.5,
                                          height: 6.5,
                                          decoration: BoxDecoration(
                                            shape: BoxShape.circle,
                                            color: StatusDot,
                                            boxShadow: Online
                                                ? const [
                                                    BoxShadow(
                                                      color: Color(0x8022C55E),
                                                      blurRadius: 5,
                                                      spreadRadius: 1,
                                                    ),
                                                  ]
                                                : null,
                                          ),
                                        ),
                                        const SizedBox(width: 4.5),
                                        Text(
                                          Online ? '在线' : '离线',
                                          style: TextStyle(
                                            fontSize: 11,
                                            fontWeight: FontWeight.w700,
                                            color: StatusColor,
                                            height: 1.1,
                                          ),
                                        ),
                                      ],
                                    ),
                                  ),
                                ],
                              ),
                              const SizedBox(height: 7),
                              Row(
                                children: [
                                  Container(
                                    width: 16,
                                    height: 16,
                                    decoration: BoxDecoration(
                                      color: Online
                                          ? Accent
                                          : Muted.withValues(alpha: 0.45),
                                      borderRadius: BorderRadius.circular(4.5),
                                    ),
                                    child: const Icon(
                                      Icons.window_rounded,
                                      size: 10.5,
                                      color: Colors.white,
                                    ),
                                  ),
                                  const SizedBox(width: 6),
                                  Expanded(
                                    child: Text(
                                      Meta.Owner.isNotEmpty
                                          ? '${Peer.Address} · ${Meta.Owner}'
                                          : Peer.Address,
                                      maxLines: 1,
                                      overflow: TextOverflow.ellipsis,
                                      style: TextStyle(
                                        fontSize: 12.5,
                                        color: Muted,
                                        fontFeatures: const [
                                          FontFeature.tabularFigures(),
                                        ],
                                      ),
                                    ),
                                  ),
                                ],
                              ),
                            ],
                          ),
                        ),
                        const SizedBox(width: 8),
                        ColorOsIcon(
                          ColorOsGlyph.ChevronRight,
                          ColorValue: Muted,
                          Size: 17,
                          Filled: false,
                        ),
                      ],
                    ),
                  ),
                ),
              ),
            ],
          ),
        ),
      ),
    ),
  );
  }

  // ================= TAB 2：远程协助（手机极简大卡片 / 平板居中对称双卡工作区） =================
  Widget _AssistTab(
    BuildContext Context, {
    bool IsWide = false,
    bool IsMedium = false,
  }) {
    final Dark = Theme.of(Context).brightness == Brightness.dark;
    final Accent = ColorOsPalette.Accent(Dark);
    final Subtle = ColorOsPalette.SurfaceSubtle(Dark);
    final Ink = ColorOsPalette.Ink(Dark);
    final Muted = ColorOsPalette.Muted(Dark);
    final Hairline = ColorOsPalette.Hairline(Dark);
    final HorizontalPad = IsWide ? 28.0 : (IsMedium ? 24.0 : 16.0);
    final RecentPeer = _RecentPeer == null
        ? _Devices.firstOrNull
        : _Devices.where((D) => D.Fingerprint == _RecentPeer).firstOrNull ??
              _Devices.firstOrNull;

    final MainCard = LuminousGlassCard(
      Radius: 22,
      Padding: const EdgeInsets.fromLTRB(22, 24, 22, 22),
      Margin: EdgeInsets.zero,
      Child: ValueListenableBuilder<TextEditingValue>(
        valueListenable: _AssistCode,
        builder: (Context, Value, _) {
          final Ready = Value.text.trim().isNotEmpty && !_AssistBusy;
          return Column(
            crossAxisAlignment: CrossAxisAlignment.stretch,
            children: [
              Text(
                '远控伙伴设备',
                style: TextStyle(
                  fontSize: 19,
                  fontWeight: FontWeight.w700,
                  color: Ink,
                ),
              ),
              const SizedBox(height: 8),
              Text(
                '输入对方添加码、8 位中继码或局域网 IP，连接后原生支持触控与键鼠控制',
                style: TextStyle(
                  fontSize: 13.5,
                  height: 1.5,
                  color: Muted,
                ),
              ),
              const SizedBox(height: 22),
              Text(
                '伙伴的添加码 / 设备地址',
                style: TextStyle(
                  fontSize: 14,
                  fontWeight: FontWeight.w600,
                  color: Ink,
                ),
              ),
              const SizedBox(height: 10),
              TextField(
                controller: _AssistCode,
                enabled: !_AssistBusy,
                textInputAction: TextInputAction.go,
                onSubmitted: (_) => unawaited(_SubmitAssist()),
                style: TextStyle(fontSize: 15, color: Ink),
                decoration: InputDecoration(
                  hintText: '粘贴添加码或输入主机 IP',
                  hintStyle: TextStyle(color: Muted, fontSize: 14),
                  filled: true,
                  fillColor: Subtle,
                  contentPadding: const EdgeInsets.symmetric(
                    horizontal: 16,
                    vertical: 14,
                  ),
                  suffixIcon: Value.text.isNotEmpty
                      ? IconButton(
                          tooltip: '清空',
                          onPressed: _AssistCode.clear,
                          icon: Icon(
                            Icons.close_rounded,
                            size: 18,
                            color: Muted,
                          ),
                        )
                      : TextButton(
                          onPressed: () async {
                            final Clip = await Clipboard.getData(
                              Clipboard.kTextPlain,
                            );
                            final TextVal = Clip?.text?.trim() ?? '';
                            if (TextVal.isNotEmpty) {
                              _AssistCode.text = TextVal;
                              HapticCue.Tap();
                            }
                          },
                          child: Text(
                            '粘贴',
                            style: TextStyle(
                              fontSize: 13,
                              fontWeight: FontWeight.w600,
                              color: Accent,
                            ),
                          ),
                        ),
                  border: OutlineInputBorder(
                    borderRadius: BorderRadius.circular(14),
                    borderSide: BorderSide.none,
                  ),
                ),
              ),
              const SizedBox(height: 22),
              SizedBox(
                height: 48,
                child: FilledButton(
                  style: FilledButton.styleFrom(
                    backgroundColor: Ready
                        ? Accent
                        : Accent.withValues(alpha: Dark ? 0.28 : 0.35),
                    foregroundColor: Colors.white,
                    shape: RoundedRectangleBorder(
                      borderRadius: BorderRadius.circular(14),
                    ),
                  ),
                  onPressed: _AssistBusy
                      ? null
                      : () => unawaited(_SubmitAssist()),
                  child: Text(
                    _AssistBusy ? '正在建立连接…' : '开始远控',
                    style: const TextStyle(
                      fontSize: 15.5,
                      fontWeight: FontWeight.w600,
                    ),
                  ),
                ),
              ),
              if (!IsWide) ...[
                const SizedBox(height: 18),
                Row(
                  mainAxisAlignment: MainAxisAlignment.center,
                  children: [
                    TextButton(
                      onPressed: _ConnectRecent,
                      child: Text(
                        '最近连接',
                        style: TextStyle(
                          color: Accent,
                          fontSize: 14,
                          fontWeight: FontWeight.w500,
                        ),
                      ),
                    ),
                    Container(
                      width: 1,
                      height: 14,
                      margin: const EdgeInsets.symmetric(horizontal: 14),
                      color: Hairline,
                    ),
                    TextButton(
                      onPressed: _Busy ? null : _ScanAndAdd,
                      child: Text(
                        '扫码添加',
                        style: TextStyle(
                          color: Accent,
                          fontSize: 14,
                          fontWeight: FontWeight.w500,
                        ),
                      ),
                    ),
                  ],
                ),
              ],
            ],
          );
        },
      ),
    );

    final TabletShortcuts = Column(
      crossAxisAlignment: CrossAxisAlignment.stretch,
      children: [
        LuminousGlassCard(
          Radius: 22,
          Padding: EdgeInsets.zero,
          Margin: EdgeInsets.zero,
          Child: Column(
            children: [
              InkWell(
                onTap: _Busy ? null : _ScanAndAdd,
                child: Padding(
                  padding: const EdgeInsets.fromLTRB(18, 18, 16, 18),
                  child: Row(
                    children: [
                      Container(
                        width: 42,
                        height: 42,
                        decoration: BoxDecoration(
                          color: Accent.withValues(alpha: Dark ? 0.20 : 0.11),
                          borderRadius: BorderRadius.circular(13),
                        ),
                        child: Icon(
                          Icons.qr_code_scanner_rounded,
                          color: Accent,
                          size: 21,
                        ),
                      ),
                      const SizedBox(width: 14),
                      Expanded(
                        child: Column(
                          crossAxisAlignment: CrossAxisAlignment.start,
                          children: [
                            Text(
                              '扫码添加',
                              style: TextStyle(
                                fontSize: 15.5,
                                fontWeight: FontWeight.w600,
                                color: Ink,
                              ),
                            ),
                            const SizedBox(height: 2),
                            Text(
                              '直接扫描电脑端二维码配对连接',
                              style: TextStyle(fontSize: 12.5, color: Muted),
                            ),
                          ],
                        ),
                      ),
                      ColorOsIcon(
                        ColorOsGlyph.ChevronRight,
                        ColorValue: Muted,
                        Size: 17,
                      ),
                    ],
                  ),
                ),
              ),
              Divider(
                height: 0.5,
                thickness: 0.5,
                indent: 72,
                color: Hairline,
              ),
              InkWell(
                onTap: _ConnectRecent,
                child: Padding(
                  padding: const EdgeInsets.fromLTRB(18, 18, 16, 18),
                  child: Row(
                    children: [
                      Container(
                        width: 42,
                        height: 42,
                        decoration: BoxDecoration(
                          color: Subtle,
                          borderRadius: BorderRadius.circular(13),
                        ),
                        child: Icon(
                          Icons.history_rounded,
                          color: Ink,
                          size: 21,
                        ),
                      ),
                      const SizedBox(width: 14),
                      Expanded(
                        child: Column(
                          crossAxisAlignment: CrossAxisAlignment.start,
                          children: [
                            Text(
                              '最近连接',
                              style: TextStyle(
                                fontSize: 15.5,
                                fontWeight: FontWeight.w600,
                                color: Ink,
                              ),
                            ),
                            const SizedBox(height: 2),
                            Text(
                              RecentPeer != null
                                  ? '${RecentPeer.Name} · ${RecentPeer.Address}'
                                  : '暂无最近连接记录',
                              maxLines: 1,
                              overflow: TextOverflow.ellipsis,
                              style: TextStyle(fontSize: 12.5, color: Muted),
                            ),
                          ],
                        ),
                      ),
                      ColorOsIcon(
                        ColorOsGlyph.ChevronRight,
                        ColorValue: Muted,
                        Size: 17,
                      ),
                    ],
                  ),
                ),
              ),
            ],
          ),
        ),
        const SizedBox(height: 12),
        Padding(
          padding: const EdgeInsets.symmetric(horizontal: 6),
          child: Text(
            '同账号局域网电脑无需输入添加码，可在「我的设备」中离线自动发现并免批准直连。',
            style: TextStyle(fontSize: 12.5, height: 1.5, color: Muted),
          ),
        ),
      ],
    );

    return SafeArea(
      left: !IsWide,
      bottom: false,
      child: Column(
        crossAxisAlignment: CrossAxisAlignment.stretch,
        children: [
          Padding(
            padding: EdgeInsets.fromLTRB(
              HorizontalPad + (IsWide ? 2 : 4),
              IsWide ? 18 : 14,
              HorizontalPad,
              12,
            ),
            child: Text(
              '远程协助',
              style: TextStyle(
                fontSize: IsWide ? 28 : 26,
                fontWeight: FontWeight.w700,
                color: Ink,
                letterSpacing: -0.4,
              ),
            ),
          ),
          Expanded(
            child: ListView(
              padding: EdgeInsets.fromLTRB(
                HorizontalPad,
                IsWide ? 14 : 4,
                HorizontalPad,
                IsWide ? 36 : 112,
              ),
              children: [
                if (IsWide)
                  Center(
                    child: ConstrainedBox(
                      constraints: const BoxConstraints(maxWidth: 860),
                      child: Column(
                        crossAxisAlignment: CrossAxisAlignment.stretch,
                        children: [
                          if (_Issue != null) ...[
                            _NoticeBanner(Context, Accent),
                            const SizedBox(height: 14),
                          ],
                          Row(
                            crossAxisAlignment: CrossAxisAlignment.start,
                            children: [
                              Expanded(flex: 6, child: MainCard),
                              const SizedBox(width: 18),
                              Expanded(flex: 4, child: TabletShortcuts),
                            ],
                          ),
                        ],
                      ),
                    ),
                  )
                else if (IsMedium)
                  Center(
                    child: ConstrainedBox(
                      constraints: const BoxConstraints(maxWidth: 540),
                      child: Column(
                        crossAxisAlignment: CrossAxisAlignment.stretch,
                        children: [
                          if (_Issue != null) ...[
                            _NoticeBanner(Context, Accent),
                            const SizedBox(height: 12),
                          ],
                          MainCard,
                        ],
                      ),
                    ),
                  )
                else ...[
                  if (_Issue != null) ...[
                    _NoticeBanner(Context, Accent),
                    const SizedBox(height: 12),
                  ],
                  MainCard,
                ],
              ],
            ),
          ),
        ],
      ),
    );
  }

  // ================= TAB 3：我的（手机开放式菜单 / 平板双栏常驻设置台） =================
  Widget _ProfileTab(
    BuildContext Context, {
    bool IsWide = false,
    bool IsMedium = false,
  }) {
    final Dark = Theme.of(Context).brightness == Brightness.dark;
    final Accent = ColorOsPalette.Accent(Dark);
    final Ink = ColorOsPalette.Ink(Dark);
    final Muted = ColorOsPalette.Muted(Dark);
    final Hairline = ColorOsPalette.Hairline(Dark);

    Widget BuildMenuColumn({required bool Split}) {
      final AccountSelected = Split && _ProfileSubPane == 'account';
      return ListView(
        padding: EdgeInsets.fromLTRB(
          Split ? 0 : 16,
          Split ? 18 : 18,
          Split ? 0 : 16,
          Split ? 32 : 112,
        ),
        children: [
          if (Split)
            Padding(
              padding: const EdgeInsets.fromLTRB(4, 0, 4, 18),
              child: Text(
                '我的',
                style: TextStyle(
                  fontSize: 28,
                  fontWeight: FontWeight.w700,
                  color: Ink,
                  letterSpacing: -0.4,
                ),
              ),
            ),
          // 顶部个人头像栏（带真实阻尼按压反馈，平板双栏点击直接在右侧打开同账号配置）
          SpringPressable(
            OnTap: Split
                ? () {
                    HapticCue.Detent();
                    setState(() => _ProfileSubPane = 'account');
                  }
                : _SaveAccountName,
            PressedScale: 0.975,
            BorderRadiusValue: 20,
            Child: AnimatedContainer(
              duration: const Duration(milliseconds: 160),
              padding: EdgeInsets.fromLTRB(
                Split ? 16 : 4,
                Split ? 14 : 4,
                Split ? 10 : 4,
                Split ? 14 : 22,
              ),
              margin: EdgeInsets.only(bottom: Split ? 16 : 0),
              decoration: Split
                  ? BoxDecoration(
                      color: AccountSelected
                          ? Accent.withValues(alpha: Dark ? 0.18 : 0.10)
                          : ColorOsPalette.Surface(Dark),
                      borderRadius: BorderRadius.circular(22),
                      border: Border.all(
                        color: AccountSelected
                            ? Accent.withValues(alpha: Dark ? 0.42 : 0.30)
                            : (Dark
                                  ? Colors.white.withValues(alpha: 0.06)
                                  : Colors.black.withValues(alpha: 0.04)),
                        width: AccountSelected ? 1.1 : 0.65,
                      ),
                      boxShadow: [
                        BoxShadow(
                          color: Colors.black.withValues(
                            alpha: Dark ? 0.20 : 0.04,
                          ),
                          blurRadius: 16,
                          spreadRadius: -3,
                          offset: const Offset(0, 6),
                        ),
                      ],
                    )
                  : null,
              child: Row(
                children: [
                  Container(
                    width: Split ? 48 : 64,
                    height: Split ? 48 : 64,
                    decoration: BoxDecoration(
                      shape: BoxShape.circle,
                      color: Accent,
                    ),
                    child: Center(
                      child: _AccountName.isNotEmpty
                          ? Text(
                              _AccountName.characters.first.toUpperCase(),
                              style: TextStyle(
                                color: Colors.white,
                                fontSize: Split ? 20 : 26,
                                fontWeight: FontWeight.w700,
                              ),
                            )
                          : Icon(
                              Icons.person_rounded,
                              color: Colors.white,
                              size: Split ? 25 : 34,
                            ),
                    ),
                  ),
                  const SizedBox(width: 14),
                  Expanded(
                    child: Column(
                      crossAxisAlignment: CrossAxisAlignment.start,
                      children: [
                        Text(
                          _AccountName.isEmpty ? '点击登录同账号' : _AccountName,
                          maxLines: 1,
                          overflow: TextOverflow.ellipsis,
                          style: TextStyle(
                            fontSize: Split ? 16.5 : 21,
                            fontWeight: FontWeight.w700,
                            color: Ink,
                          ),
                        ),
                        const SizedBox(height: 3),
                        Row(
                          children: [
                            Flexible(
                              child: Text(
                                _AccountTag.isNotEmpty
                                    ? '同账号免批准直连已就绪'
                                    : '离线同账号直连',
                                maxLines: 1,
                                overflow: TextOverflow.ellipsis,
                                style: TextStyle(
                                  fontSize: Split ? 12.5 : 13.5,
                                  color: Muted,
                                ),
                              ),
                            ),
                            if (!Split)
                              Icon(
                                Icons.chevron_right_rounded,
                                size: 16,
                                color: Muted,
                              ),
                          ],
                        ),
                      ],
                    ),
                  ),
                  IconButton(
                    tooltip: '扫一扫添加电脑',
                    onPressed: _Busy ? null : _ScanAndAdd,
                    icon: Icon(
                      Icons.qr_code_scanner_rounded,
                      color: Ink,
                      size: Split ? 21 : 24,
                    ),
                  ),
                ],
              ),
            ),
          ),

          // 板块一：连接与安全
          const ColorOsSectionTitle('连接与安全'),
          LuminousGlassCard(
            Radius: 22,
            Padding: EdgeInsets.zero,
            Margin: const EdgeInsets.only(bottom: 14),
            Child: Column(
              children: [
                _UuMenuRow(
                  Glyph: ColorOsGlyph.Relay,
                  Tone: Accent,
                  Title: '自建中继服务',
                  Subtitle: _Relay == null
                      ? '未配置'
                      : '${_Relay!.Address}:${_Relay!.Port}',
                  Ink: Ink,
                  Muted: Muted,
                  Selected: Split && _ProfileSubPane == 'relay',
                  OnTap: _Identity == null || _Busy
                      ? null
                      : Split
                          ? () {
                              HapticCue.Detent();
                              setState(() => _ProfileSubPane = 'relay');
                            }
                          : () async {
                              await Navigator.push(
                                Context,
                                ColorOsPageRoute(
                                  (_) => RelayPage(_Identity!, _Relay, _Store),
                                ),
                              );
                              if (mounted) await _Load();
                            },
                ),
                if (_Identity != null) ...[
                  Divider(
                    height: 0.5,
                    thickness: 0.5,
                    indent: 66,
                    color: Hairline,
                  ),
                  _UuMenuRow(
                    Glyph: ColorOsGlyph.Fingerprint,
                    Tone: ColorOsPalette.AccentGray(Dark),
                    Title: '本机证书指纹',
                    Subtitle: Split
                        ? null
                        : '${_Identity!.Fingerprint.toUpperCase().substring(0, 12)}…',
                    Ink: Ink,
                    Muted: Muted,
                    Selected: Split && _ProfileSubPane == 'fingerprint',
                    OnTap: Split
                        ? () {
                            HapticCue.Detent();
                            setState(() => _ProfileSubPane = 'fingerprint');
                          }
                        : () => Navigator.push(
                            Context,
                            ColorOsPageRoute(
                              (_) => FingerprintPage(Identity: _Identity!),
                            ),
                          ),
                  ),
                ],
              ],
            ),
          ),

          // 板块二：系统与设置
          const ColorOsSectionTitle('通用'),
          LuminousGlassCard(
            Radius: 22,
            Padding: EdgeInsets.zero,
            Margin: EdgeInsets.zero,
            Child: _UuMenuRow(
              Glyph: ColorOsGlyph.Settings,
              Tone: ColorOsPalette.AccentGray(Dark),
              Title: '设置',
              Subtitle: Split ? null : '外观、安全与通知',
              Ink: Ink,
              Muted: Muted,
              Selected: Split && _ProfileSubPane == 'settings',
              OnTap: Split
                  ? () {
                      HapticCue.Detent();
                      setState(() => _ProfileSubPane = 'settings');
                    }
                  : () => Navigator.push(
                      Context,
                      ColorOsPageRoute(
                        (_) => _BuildSettingsPage(Embedded: false),
                      ),
                    ),
            ),
          ),
        ],
      );
    }

    if (IsWide) {
      // 黄金比例 46:54 居中平衡双栏（告别左窄右宽失衡与刺眼竖线，左右顶标题严格同基线对齐）
      return SafeArea(
        left: false,
        bottom: false,
        child: Padding(
          padding: const EdgeInsets.symmetric(horizontal: 28),
          child: Center(
            child: ConstrainedBox(
              constraints: const BoxConstraints(maxWidth: 960),
              child: Row(
                crossAxisAlignment: CrossAxisAlignment.stretch,
                children: [
                  Expanded(
                    flex: 46,
                    child: BuildMenuColumn(Split: true),
                  ),
                  const SizedBox(width: 28),
                  Expanded(
                    flex: 54,
                    child: AnimatedSwitcher(
                      duration: const Duration(milliseconds: 200),
                      switchInCurve: const Cubic(0.22, 1.0, 0.36, 1.0),
                      switchOutCurve: Curves.easeInCubic,
                      child: KeyedSubtree(
                        key: ValueKey('profile_pane_$_ProfileSubPane'),
                        child: _BuildProfileSubPane(),
                      ),
                    ),
                  ),
                ],
              ),
            ),
          ),
        ),
      );
    }

    final Menu = BuildMenuColumn(Split: false);
    return SafeArea(
      bottom: false,
      child: IsMedium
          ? Center(
              child: ConstrainedBox(
                constraints: const BoxConstraints(maxWidth: 560),
                child: Menu,
              ),
            )
          : Menu,
    );
  }

  MobileSettingsPage _BuildSettingsPage({required bool Embedded}) =>
      MobileSettingsPage(
        LockedOnLeave: widget.LockedOnLeave,
        OnToggleLock: widget.ToggleLock,
        HapticsEnabled: _HapticsEnabled,
        OnToggleHaptics: (Value) {
          setState(() => _HapticsEnabled = Value);
          HapticCue.Enabled = Value;
          unawaited(
            _Store.UpdateMap('preferences', (Fields) {
              Fields['haptics'] = Value;
            }).catchError((Object _) {}),
          );
        },
        NotificationsEnabled: _Tasks.NotificationsEnabled,
        OnToggleNotifications: () async {
          await _Tasks.EnableNotifications();
          if (mounted) setState(() {});
        },
        Embedded: Embedded,
      );

  Widget _BuildProfileSubPane() {
    switch (_ProfileSubPane) {
      case 'account':
        return AccountPage(
          InitialName: _AccountName,
          InitialSecretHex: _AccountSecretHex,
          PairedCount: _Devices.length,
          Identity: _Identity,
          Embedded: true,
          OnSaved: (Saved) => unawaited(_ApplyAccountResult(Saved)),
        );
      case 'relay':
        if (_Identity != null) {
          return RelayPage(
            _Identity!,
            _Relay,
            _Store,
            Embedded: true,
            OnSaved: () => unawaited(_Load()),
          );
        }
        return _BuildSettingsPage(Embedded: true);
      case 'fingerprint':
        if (_Identity != null) {
          return FingerprintPage(Identity: _Identity!, Embedded: true);
        }
        return _BuildSettingsPage(Embedded: true);
      default:
        return _BuildSettingsPage(Embedded: true);
    }
  }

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

class _GroupHeader extends StatelessWidget {
  const _GroupHeader({
    required this.Title,
    required this.Expanded,
    required this.Muted,
    this.DotColor,
    required this.OnTap,
  });

  final String Title;
  final bool Expanded;
  final Color Muted;
  final Color? DotColor;
  final VoidCallback OnTap;

  @override
  Widget build(BuildContext Context) => GestureDetector(
    behavior: HitTestBehavior.opaque,
    onTap: OnTap,
    child: Padding(
      padding: const EdgeInsets.fromLTRB(4, 4, 4, 9),
      child: Row(
        children: [
          if (DotColor != null) ...[
            Container(
              width: 6.5,
              height: 6.5,
              decoration: BoxDecoration(
                shape: BoxShape.circle,
                color: DotColor,
              ),
            ),
            const SizedBox(width: 6),
          ],
          Text(
            Title,
            style: TextStyle(
              fontSize: 13.5,
              fontWeight: FontWeight.w600,
              color: Muted,
              fontFeatures: const [FontFeature.tabularFigures()],
            ),
          ),
          const SizedBox(width: 3),
          AnimatedRotation(
            turns: Expanded ? 0.0 : -0.5,
            duration: const Duration(milliseconds: 180),
            curve: Curves.easeOutCubic,
            child: Icon(
              Icons.keyboard_arrow_up_rounded,
              size: 17,
              color: Muted,
            ),
          ),
        ],
      ),
    ),
  );
}

class _UuMenuRow extends StatelessWidget {
  const _UuMenuRow({
    required this.Glyph,
    required this.Tone,
    required this.Title,
    this.Subtitle,
    required this.Ink,
    required this.Muted,
    this.Selected = false,
    this.OnTap,
  });

  final ColorOsGlyph Glyph;
  final Color Tone;
  final String Title;
  final String? Subtitle;
  final Color Ink;
  final Color Muted;
  final bool Selected;
  final VoidCallback? OnTap;

  @override
  Widget build(BuildContext Context) {
    final Dark = Theme.of(Context).brightness == Brightness.dark;
    final Accent = ColorOsPalette.Accent(Dark);
    return InkWell(
      onTap: OnTap,
      child: AnimatedContainer(
        duration: const Duration(milliseconds: 160),
        color: Selected
            ? Accent.withValues(alpha: Dark ? 0.18 : 0.09)
            : Colors.transparent,
        padding: const EdgeInsets.symmetric(horizontal: 16, vertical: 13),
        child: Row(
          children: [
            LuminousIconBadge(
              Glyph: Glyph,
              Tone: Selected ? Accent : Tone,
              Size: 36,
            ),
            const SizedBox(width: 14),
            Expanded(
              child: Text(
                Title,
                style: TextStyle(
                  fontSize: 15.5,
                  fontWeight: Selected ? FontWeight.w600 : FontWeight.w500,
                  color: Selected ? Accent : Ink,
                ),
              ),
            ),
            if (Subtitle != null) ...[
              Text(
                Subtitle!,
                maxLines: 1,
                overflow: TextOverflow.ellipsis,
                style: TextStyle(fontSize: 13, color: Muted),
              ),
              const SizedBox(width: 6),
            ],
            ColorOsIcon(
              ColorOsGlyph.ChevronRight,
              ColorValue: Selected ? Accent : Muted,
              Size: 17,
              Filled: false,
            ),
          ],
        ),
      ),
    );
  }
}

/// 仿 UU远程 Windows 11 质感桌面缩略图（柔和蓝青渐层 + 流体弧面，零廉价卡通元素）。
class _UuWallpaperPainter extends CustomPainter {
  const _UuWallpaperPainter({required this.Dark, required this.Online});

  final bool Dark;
  final bool Online;

  @override
  void paint(Canvas CanvasValue, Size SizeValue) {
    final RectFull = Offset.zero & SizeValue;
    final BgPaint = Paint()
      ..shader = LinearGradient(
        begin: Alignment.topLeft,
        end: Alignment.bottomRight,
        colors: Online
            ? (Dark
                  ? const [Color(0xFF172554), Color(0xFF1D4ED8), Color(0xFF0EA5E9)]
                  : const [Color(0xFFDBEAFE), Color(0xFF93C5FD), Color(0xFF3B82F6)])
            : (Dark
                  ? const [Color(0xFF1E293B), Color(0xFF334155)]
                  : const [Color(0xFFE2E8F0), Color(0xFFCBD5E1)]),
      ).createShader(RectFull);
    CanvasValue.drawRect(RectFull, BgPaint);

    // 柔和丝带几何光斑（模拟 Windows 11 Bloom 桌面观感）
    final Path1 = Path()
      ..moveTo(SizeValue.width * 0.15, SizeValue.height)
      ..quadraticBezierTo(
        SizeValue.width * 0.45,
        SizeValue.height * 0.28,
        SizeValue.width * 0.92,
        SizeValue.height * 0.35,
      )
      ..lineTo(SizeValue.width, SizeValue.height)
      ..close();
    CanvasValue.drawPath(
      Path1,
      Paint()
        ..color = (Online ? const Color(0xFF1D4ED8) : const Color(0xFF64748B))
            .withValues(alpha: Dark ? 0.45 : 0.38),
    );

    final Path2 = Path()
      ..moveTo(SizeValue.width * 0.32, SizeValue.height)
      ..quadraticBezierTo(
        SizeValue.width * 0.62,
        SizeValue.height * 0.48,
        SizeValue.width,
        SizeValue.height * 0.62,
      )
      ..lineTo(SizeValue.width, SizeValue.height)
      ..close();
    CanvasValue.drawPath(
      Path2,
      Paint()
        ..color = (Online ? const Color(0xFF2563EB) : const Color(0xFF475569))
            .withValues(alpha: Dark ? 0.55 : 0.48),
    );
  }

  @override
  bool shouldRepaint(covariant _UuWallpaperPainter Old) =>
      Old.Dark != Dark || Old.Online != Online;
}
