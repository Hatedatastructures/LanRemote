import 'dart:async';

import 'package:local_auth_platform_interface/local_auth_platform_interface.dart';
import 'package:material_ui/material_ui.dart';

import 'coloros_icons.dart';
import 'coloros_style.dart';
import 'live_island.dart';
import 'motion/page_routes.dart';
import 'native_bridges.dart';
import 'phone_host/phone_host_bridge.dart';
import 'phone_host/phone_host_page.dart';

/// 移动端独立「设置」二级页：集中收纳外观显示、安全认证、细腻触觉反馈与系统实况通知（ColorOS 17 分组风格）。
class MobileSettingsPage extends StatefulWidget {
  const MobileSettingsPage({
    super.key,
    required this.LockedOnLeave,
    required this.OnToggleLock,
    required this.HapticsEnabled,
    required this.OnToggleHaptics,
    required this.NotificationsEnabled,
    required this.OnToggleNotifications,
    this.Embedded = false,
  });

  final bool LockedOnLeave;
  final Future<String?> Function() OnToggleLock;
  final bool HapticsEnabled;
  final ValueChanged<bool> OnToggleHaptics;
  final bool NotificationsEnabled;
  final Future<void> Function() OnToggleNotifications;
  final bool Embedded;

  @override
  State<MobileSettingsPage> createState() => _MobileSettingsPageState();
}

class _MobileSettingsPageState extends State<MobileSettingsPage>
    with WidgetsBindingObserver {
  late bool _Locked = widget.LockedOnLeave;
  late bool _Haptics = widget.HapticsEnabled;
  late bool _Notifications = widget.NotificationsEnabled;
  LiveActivityCapabilities _Caps = const LiveActivityCapabilities();
  bool _AuthSupported = true;
  bool _Busy = false;
  DateTime? _LastRejectToastAt;

  @override
  void initState() {
    super.initState();
    WidgetsBinding.instance.addObserver(this);
    unawaited(_LoadSystemState());
  }

  @override
  void dispose() {
    WidgetsBinding.instance.removeObserver(this);
    super.dispose();
  }

  @override
  void didChangeAppLifecycleState(AppLifecycleState State) {
    if (State == AppLifecycleState.resumed) {
      unawaited(_LoadSystemState());
    }
  }

  Future<void> _LoadSystemState() async {
    final Caps = await TaskNotificationBridge.ReadLiveCapabilities();
    var Supported = true;
    try {
      Supported = await LocalAuthPlatform.instance.isDeviceSupported();
    } catch (_) {
      Supported = false;
    }
    if (mounted) {
      setState(() {
        _Caps = Caps;
        _AuthSupported = Supported;
        if (!Caps.HasNotificationPermission) {
          _Notifications = false;
        }
      });
    }
  }

  /// 使用悬浮底部的 SnackBar 提示，绝不往列表顶部插入/移除卡片，杜绝页面抖动抽搐。
  void _ShowToast(String Message) {
    if (!mounted) return;
    final Messenger = ScaffoldMessenger.maybeOf(context);
    if (Messenger == null) return;
    Messenger.clearSnackBars();
    Messenger.showSnackBar(
      SnackBar(
        content: Text(Message),
        behavior: SnackBarBehavior.floating,
        duration: const Duration(milliseconds: 2200),
        margin: const EdgeInsets.fromLTRB(18, 0, 18, 18),
        shape: RoundedRectangleBorder(borderRadius: BorderRadius.circular(14)),
      ),
    );
  }

  Future<void> _HandleLock(bool _) async {
    if (_Busy) return;
    if (!_AuthSupported) {
      final Now = DateTime.now();
      if (_LastRejectToastAt == null ||
          Now.difference(_LastRejectToastAt!) > const Duration(milliseconds: 900)) {
        _LastRejectToastAt = Now;
        HapticCue.ErrorReject();
        _ShowToast('未检测到系统锁屏密码或生物识别，请先在系统设置中开启。');
      }
      return;
    }
    setState(() => _Busy = true);
    try {
      final Issue = await widget.OnToggleLock();
      if (!mounted) return;
      if (Issue != null) {
        HapticCue.ErrorReject();
        _ShowToast(Issue);
      } else {
        final Next = !_Locked;
        HapticCue.Toggle(Next);
        setState(() => _Locked = Next);
      }
    } finally {
      if (mounted) setState(() => _Busy = false);
    }
  }

  Future<void> _HandleNotifications(bool Next) async {
    if (!Next) {
      HapticCue.Toggle(false);
      setState(() => _Notifications = false);
      LiveIslandController.Instance.ClearAll();
      return;
    }
    await widget.OnToggleNotifications();
    await _LoadSystemState();
    if (mounted && _Caps.HasNotificationPermission) {
      HapticCue.Toggle(true);
      setState(() => _Notifications = true);
    }
  }

  Future<void> _SendLiveTest() async {
    if (!_Notifications) {
      await widget.OnToggleNotifications();
      await _LoadSystemState();
    }
    if (!_Notifications) {
      HapticCue.ErrorReject();
      _ShowToast('请先允许通知权限，再体验系统实况通知。');
      return;
    }
    HapticCue.Confirm();
    LiveIslandController.Instance.StartSystemNotificationTest();
    _ShowToast(
      _Caps.PromotedSupported
          ? '已通过系统 Live Updates 接口发送实况测试，请查看状态栏与锁屏。'
          : '已通过系统通知接口发送 6 秒实况测试，下拉状态栏或锁屏即可查看。',
    );
  }

  @override
  Widget build(BuildContext Context) {
    final Dark = Theme.of(Context).brightness == Brightness.dark;
    final Accent = ColorOsPalette.Accent(Dark);
    final Mint = ColorOsPalette.AccentMint(Dark);
    final Red = ColorOsPalette.AccentRed(Dark);
    final Hairline = ColorOsPalette.Hairline(Dark);

    final LiveSubtitle = _Caps.PromotedSupported
        ? (_Caps.CanPostPromoted
              ? '已接入 Android 16 原生实况通知（状态栏胶囊已启用）'
              : '系统支持原生实况通知，可在系统通知设置中开启')
        : (_Notifications
              ? '已开启系统实况卡片与后台前台保活（Android 16+ 自动升级胶囊）'
              : '开启后可展示锁屏实况与传输进度，防后台断连');

    final ListContent = ListView(
      padding: EdgeInsets.fromLTRB(
        widget.Embedded ? 0 : 16,
        widget.Embedded ? 18 : 10,
        widget.Embedded ? 0 : 16,
        32,
      ),
      children: [
        if (widget.Embedded) ...[
          Padding(
            padding: const EdgeInsets.fromLTRB(4, 0, 4, 18),
            child: Text(
              '设置',
              style: TextStyle(
                fontSize: 28,
                fontWeight: FontWeight.w700,
                color: ColorOsPalette.Ink(Dark),
                letterSpacing: -0.4,
              ),
            ),
          ),
        ],
        const ColorOsSectionTitle('外观显示'),
              LuminousGlassCard(
                Radius: 22,
                Padding: const EdgeInsets.all(14),
                Child: ValueListenableBuilder<ThemeMode>(
                  valueListenable: MobileThemeMode,
                  builder: (Context, Mode, _) {
                    final Selected = switch (Mode) {
                      ThemeMode.system => 0,
                      ThemeMode.light => 1,
                      ThemeMode.dark => 2,
                    };
                    return Column(
                      crossAxisAlignment: CrossAxisAlignment.stretch,
                      children: [
                        ColorOsSegmentedPill(
                          Labels: const ['跟随系统', '浅色', '深色'],
                          SelectedIndex: Selected,
                          OnChanged: (Index) {
                            if (Index != Selected) HapticCue.Detent();
                            final Next = switch (Index) {
                              1 => ThemeMode.light,
                              2 => ThemeMode.dark,
                              _ => ThemeMode.system,
                            };
                            unawaited(SetMobileThemeMode(Next));
                          },
                        ),
                        const SizedBox(height: 10),
                        Padding(
                          padding: const EdgeInsets.symmetric(horizontal: 4),
                          child: Text(
                            switch (Mode) {
                              ThemeMode.system => '随系统深浅色模式自动切换',
                              ThemeMode.light => '始终使用 ColorOS 浅色天光主题',
                              ThemeMode.dark => '始终使用 ColorOS 深邃暗色主题',
                            },
                            style: Theme.of(Context).textTheme.bodySmall,
                          ),
                        ),
                      ],
                    );
                  },
                ),
              ),
              const ColorOsSectionTitle('隐私与安全'),
              LuminousGlassCard(
                Radius: 22,
                Padding: EdgeInsets.zero,
                Child: Column(
                  children: [
                    ColorOsSettingRow(
                      Glyph: ColorOsGlyph.Lock,
                      Tone: Mint,
                      Title: '离开后验证身份',
                      Subtitle: _AuthSupported
                          ? '切后台或锁屏后需本机认证'
                          : '需先在系统设置中开启锁屏密码或指纹',
                      Trailing: ColorOsSwitch(
                        Value: _Locked,
                        AutoHaptic: false,
                        OnChanged: _Busy ? null : _HandleLock,
                      ),
                    ),
                    if (PhoneHostChannel.Supported) ...[
                      Divider(
                        height: 0.5,
                        thickness: 0.5,
                        indent: 64,
                        color: Hairline,
                      ),
                      ColorOsSettingRow(
                        Glyph: ColorOsGlyph.Desktop,
                        Tone: Accent,
                        Title: '电脑远控本机（真息屏）',
                        Subtitle: '允许同账号或局域网共享的电脑远控本机并核验来源 IP',
                        OnTap: () => Navigator.push<void>(
                          Context,
                          ColorOsPageRoute((_) => const PhoneHostPage()),
                        ),
                      ),
                    ],
                  ],
                ),
              ),
              const ColorOsSectionTitle('触感与实况通知'),
              LuminousGlassCard(
                Radius: 22,
                Padding: EdgeInsets.zero,
                Child: Column(
                  children: [
                    ColorOsSettingRow(
                      Glyph: ColorOsGlyph.Haptics,
                      Tone: Accent,
                      Title: '清脆触觉反馈',
                      Subtitle: '仅在开关、导航切页与主操作时触发线性马达反馈',
                      Trailing: ColorOsSwitch(
                        Value: _Haptics,
                        OnChanged: (V) {
                          setState(() => _Haptics = V);
                          widget.OnToggleHaptics(V);
                        },
                      ),
                    ),
                    Divider(
                      height: 0.5,
                      thickness: 0.5,
                      indent: 64,
                      color: Hairline,
                    ),
                    ColorOsSettingRow(
                      Glyph: ColorOsGlyph.Bell,
                      Tone: Red,
                      Title: '系统实况通知',
                      Subtitle: LiveSubtitle,
                      Trailing: ColorOsSwitch(
                        Value: _Notifications,
                        OnChanged: _HandleNotifications,
                      ),
                    ),
                    Divider(
                      height: 0.5,
                      thickness: 0.5,
                      indent: 64,
                      color: Hairline,
                    ),
                    ColorOsSettingRow(
                      Glyph: ColorOsGlyph.Settings,
                      Tone: Mint,
                      Title: '系统通知与流体云权限',
                      Subtitle: '前往系统设置管理实况通知权限',
                      OnTap: () => unawaited(
                        TaskNotificationBridge.OpenNotificationSettings(),
                      ),
                    ),
                    Divider(
                      height: 0.5,
                      thickness: 0.5,
                      indent: 64,
                      color: Hairline,
                    ),
                    ColorOsSettingRow(
                      Glyph: ColorOsGlyph.Terminal,
                      Tone: const Color(0xFF6366F1),
                      Title: '发送系统实况通知测试',
                      Subtitle: '通过系统接口预览远控计时与传输进度',
                      Trailing: Icon(
                        Icons.play_circle_outline_rounded,
                        color: Accent,
                        size: 22,
                      ),
                      OnTap: _SendLiveTest,
                    ),
                  ],
                ),
              ),
            ],
          );

    if (widget.Embedded) {
      return Align(
        alignment: Alignment.topCenter,
        child: ConstrainedBox(
          constraints: const BoxConstraints(maxWidth: 540),
          child: ListContent,
        ),
      );
    }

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
          centerTitle: true,
          title: const Text('设置'),
        ),
        body: SafeArea(
          child: Center(
            child: ConstrainedBox(
              constraints: const BoxConstraints(maxWidth: 640),
              child: ListContent,
            ),
          ),
        ),
      ),
    );
  }
}
