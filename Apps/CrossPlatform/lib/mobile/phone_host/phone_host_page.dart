import 'dart:async';

import 'package:material_ui/material_ui.dart';

import '../coloros_icons.dart';
import '../coloros_style.dart';
import '../native_bridges.dart';
import 'phone_host_bridge.dart';

/// 独立解耦的「电脑远控本机（局域网真息屏被控）」配置与状态页。
class PhoneHostPage extends StatefulWidget {
  const PhoneHostPage({super.key});

  @override
  State<PhoneHostPage> createState() => _PhoneHostPageState();
}

class _PhoneHostPageState extends State<PhoneHostPage>
    with WidgetsBindingObserver {
  PhoneHostState _State = const PhoneHostState();
  StreamSubscription<PhoneHostState>? _Sub;
  bool _Busy = false;

  @override
  void initState() {
    super.initState();
    WidgetsBinding.instance.addObserver(this);
    _Sub = PhoneHostChannel.WatchState().listen((Next) {
      if (mounted) setState(() => _State = Next);
    });
    unawaited(_Refresh());
  }

  @override
  void dispose() {
    WidgetsBinding.instance.removeObserver(this);
    unawaited(_Sub?.cancel());
    super.dispose();
  }

  @override
  void didChangeAppLifecycleState(AppLifecycleState State) {
    if (State == AppLifecycleState.resumed) {
      unawaited(_Refresh());
    }
  }

  Future<void> _Refresh() async {
    final Snap = await PhoneHostChannel.GetState();
    if (mounted) setState(() => _State = Snap);
  }

  void _Toast(String Message) {
    if (!mounted) return;
    final Messenger = ScaffoldMessenger.maybeOf(context);
    if (Messenger == null) return;
    Messenger.clearSnackBars();
    Messenger.showSnackBar(
      SnackBar(
        content: Text(Message),
        behavior: SnackBarBehavior.floating,
        duration: const Duration(milliseconds: 2400),
        margin: const EdgeInsets.fromLTRB(18, 0, 18, 18),
        shape: RoundedRectangleBorder(borderRadius: BorderRadius.circular(14)),
      ),
    );
  }

  Future<void> _ToggleHost(bool Enabled) async {
    if (_Busy) return;
    setState(() => _Busy = true);
    try {
      HapticCue.Toggle(Enabled);
      final Next = await PhoneHostChannel.SetEnabled(Enabled);
      if (mounted) setState(() => _State = Next);
      if (Enabled) {
        // 等待后台真息屏引擎完成本地套接字握手（通常 200~500ms）后再判断是否需要引导激活
        await Future<void>.delayed(const Duration(milliseconds: 900));
        if (!mounted) return;
        final Settled = await PhoneHostChannel.GetState();
        if (mounted) setState(() => _State = Settled);
        if (Settled.Running && !Settled.DaemonReady) {
          _Toast('服务已启动。如尚未激活真息屏，请插 USB 并在电脑端本设备页面点击「一键激活此手机」。');
        }
      }
    } finally {
      if (mounted) setState(() => _Busy = false);
    }
  }

  @override
  Widget build(BuildContext Context) {
    final Dark = Theme.of(Context).brightness == Brightness.dark;
    final Accent = ColorOsPalette.Accent(Dark);
    final Mint = ColorOsPalette.AccentMint(Dark);
    final Red = ColorOsPalette.AccentRed(Dark);
    final Hairline = ColorOsPalette.Hairline(Dark);

    final StatusHeadline = _State.IsControlled
        ? '正在被 ${_State.ConnectedPcName} 远控'
        : !_State.Running
            ? '未开启电脑远控本机'
            : _State.DaemonReady
                ? '真息屏引擎已就绪'
                : '等待首次 USB 激活真息屏引擎';

    final StatusSub = _State.IsControlled
        ? '来源 IP：${_State.ConnectedPcIp} · ${_State.ScreenOffActive ? '当前真息屏中' : '亮屏中'}'
        : _State.LocalIp.isEmpty
            ? '请先连接与电脑相同的 Wi-Fi 局域网'
            : '本机局域网地址 ${_State.LocalIp}:${_State.Port} · 指纹 ${_State.FingerprintShort}';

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
          title: const Text('电脑远控本机'),
        ),
        body: SafeArea(
          child: Center(
            child: ConstrainedBox(
              constraints: const BoxConstraints(maxWidth: 640),
              child: ListView(
                padding: const EdgeInsets.fromLTRB(16, 12, 16, 32),
                children: [
                  LuminousGlassCard(
                    Radius: 22,
                    Padding: const EdgeInsets.all(18),
                    Child: Column(
                      crossAxisAlignment: CrossAxisAlignment.start,
                      children: [
                        Row(
                          children: [
                            Container(
                              width: 10,
                              height: 10,
                              decoration: BoxDecoration(
                                shape: BoxShape.circle,
                                color: _State.IsControlled
                                    ? Accent
                                    : (_State.Running && _State.DaemonReady)
                                        ? Mint
                                        : Colors.grey,
                              ),
                            ),
                            const SizedBox(width: 10),
                            Expanded(
                              child: Text(
                                StatusHeadline,
                                style: TextStyle(
                                  fontSize: 17,
                                  fontWeight: FontWeight.w700,
                                  color: ColorOsPalette.Ink(Dark),
                                ),
                              ),
                            ),
                          ],
                        ),
                        const SizedBox(height: 6),
                        Text(
                          StatusSub,
                          style: Theme.of(Context).textTheme.bodySmall,
                        ),
                        if (_State.LastError.isNotEmpty) ...[
                          const SizedBox(height: 8),
                          Text(
                            _State.LastError,
                            style: TextStyle(fontSize: 12.5, color: Red),
                          ),
                        ],
                        if (_State.IsControlled) ...[
                          const SizedBox(height: 14),
                          SizedBox(
                            width: double.infinity,
                            child: FilledButton(
                              style: FilledButton.styleFrom(
                                backgroundColor: Red,
                                shape: RoundedRectangleBorder(
                                  borderRadius: BorderRadius.circular(14),
                                ),
                              ),
                              onPressed: () async {
                                HapticCue.Confirm();
                                await PhoneHostChannel.DisconnectController();
                                _Toast('已断开电脑远控并恢复亮屏');
                              },
                              child: const Text('立即断开远控'),
                            ),
                          ),
                        ],
                      ],
                    ),
                  ),
                  const ColorOsSectionTitle('被控与安全策略'),
                  LuminousGlassCard(
                    Radius: 22,
                    Padding: EdgeInsets.zero,
                    Child: Column(
                      children: [
                        ColorOsSettingRow(
                          Glyph: ColorOsGlyph.Desktop,
                          Tone: Accent,
                          Title: '允许电脑局域网远控本机',
                          Subtitle: '默认仅登录同一账号的电脑可见且免批准直连',
                          Trailing: ColorOsSwitch(
                            Value: _State.Running,
                            AutoHaptic: false,
                            OnChanged: _Busy ? null : _ToggleHost,
                          ),
                        ),
                        Divider(
                          height: 0.5,
                          thickness: 0.5,
                          indent: 64,
                          color: Hairline,
                        ),
                        ColorOsSettingRow(
                          Glyph: ColorOsGlyph.Radar,
                          Tone: Mint,
                          Title: '局域网共享',
                          Subtitle: '开启后同局域网其他电脑可发现本机；未开免批准时需弹窗核对电脑 IP 后放行',
                          Trailing: ColorOsSwitch(
                            Value: _State.LanShareEnabled,
                            OnChanged: (V) async {
                              final Next = await PhoneHostChannel.UpdateSettings(
                                LanShareEnabled: V,
                                TrustedLanDirect: V ? null : false,
                              );
                              if (mounted) setState(() => _State = Next);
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
                          Glyph: ColorOsGlyph.Lock,
                          Tone: Red,
                          Title: '局域网免批准直连',
                          Subtitle: _State.LanShareEnabled
                              ? '关闭时（推荐）：非同账号电脑连接会弹出真实 IP 审批窗口供核查'
                              : '需先开启上方「局域网共享」后才可配置',
                          Trailing: ColorOsSwitch(
                            Value: _State.LanShareEnabled && _State.TrustedLanDirect,
                            OnChanged: !_State.LanShareEnabled
                                ? null
                                : (V) async {
                                    final Next = await PhoneHostChannel.UpdateSettings(
                                      TrustedLanDirect: V,
                                    );
                                    if (mounted) setState(() => _State = Next);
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
                          Glyph: ColorOsGlyph.Settings,
                          Tone: const Color(0xFF6366F1),
                          Title: '连接时自动真息屏',
                          Subtitle: '关闭手机物理屏幕背光省电防烧屏，断开自动恢复亮屏',
                          Trailing: ColorOsSwitch(
                            Value: _State.AutoScreenOff,
                            OnChanged: (V) async {
                              final Next = await PhoneHostChannel.UpdateSettings(
                                AutoScreenOff: V,
                              );
                              if (mounted) setState(() => _State = Next);
                            },
                          ),
                        ),
                      ],
                    ),
                  ),
                  const ColorOsSectionTitle('真息屏引擎与无线调试'),
                  LuminousGlassCard(
                    Radius: 22,
                    Padding: EdgeInsets.zero,
                    Child: Column(
                      children: [
                        ColorOsSettingRow(
                          Glyph: ColorOsGlyph.Terminal,
                          Tone: _State.HasWriteSecureSettings ? Mint : Accent,
                          Title: '自动无线调试授权',
                          Subtitle: _State.HasWriteSecureSettings
                              ? (_State.WirelessDebuggingOn
                                  ? '已获 WRITE_SECURE_SETTINGS 授权 · 无线调试已自动开启'
                                  : '已获授权，点此自动打开无线调试')
                              : '首次插 USB 在电脑端本设备页面点「一键激活此手机」后，以后即可由 App 自动开无线调试',
                          OnTap: () async {
                            if (_State.HasWriteSecureSettings) {
                              final Ok = await PhoneHostChannel.EnableWirelessDebugging();
                              await _Refresh();
                              _Toast(Ok ? '已自动开启系统无线调试' : '未能切换无线调试，请前往开发者选项');
                            } else {
                              _Toast('请用数据线连接电脑，在电脑端选中本手机后点击「一键激活此手机」完成首次授权。');
                            }
                          },
                        ),
                        Divider(
                          height: 0.5,
                          thickness: 0.5,
                          indent: 64,
                          color: Hairline,
                        ),
                        ColorOsSettingRow(
                          Glyph: ColorOsGlyph.TeamShield,
                          Tone: _State.BatteryExempt ? Mint : Accent,
                          Title: '允许远控期间持续后台运行',
                          Subtitle: _State.BatteryExempt
                              ? '已加入系统电池白名单 · 后台常驻与远控期间防冻结保活已开启'
                              : '点击授权忽略电池优化，防止 ColorOS / HyperOS 在后台冻结或杀进程',
                          OnTap: () async {
                            if (_State.BatteryExempt) {
                              _Toast('已开启后台免冻结白名单，远控期间允许持续后台运行');
                            } else {
                              await PhoneHostChannel.RequestBatteryExemption();
                            }
                          },
                        ),
                        Divider(
                          height: 0.5,
                          thickness: 0.5,
                          indent: 64,
                          color: Hairline,
                        ),
                        ColorOsSettingRow(
                          Glyph: ColorOsGlyph.Settings,
                          Tone: Accent,
                          Title: '打开系统开发者选项',
                          Subtitle: '一加请开「禁止权限监控」；小米请开「USB 调试（安全设置）」',
                          OnTap: () => unawaited(PhoneHostChannel.OpenDeveloperOptions()),
                        ),
                      ],
                    ),
                  ),
                ],
              ),
            ),
          ),
        ),
      ),
    );
  }
}
