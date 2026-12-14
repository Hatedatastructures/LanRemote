import 'dart:io' show File, Platform;

import 'package:fluent_ui/fluent_ui.dart' as fluent;
import 'package:material_ui/material_ui.dart';

import '../../winui3_controls.dart';
import '../../workspace.dart';
import '../../workspace_controller.dart';
import '../../workspace_pages.dart';
import '../../workspace_widgets.dart';
import 'device_cards.dart';

class DeviceCenterpiecePane extends StatelessWidget {
  const DeviceCenterpiecePane({
    super.key,
    required this.Model,
    required this.View,
    required this.Device,
    required this.Manage,
    required this.Receive,
  });

  final WorkspaceController Model;
  final WorkspaceSnapshot View;
  final RemoteDevice Device;
  final DeviceAction Manage;
  final VoidCallback Receive;

  @override
  Widget build(BuildContext Context) {
    final DirectPhoneHost =
        Device.PhoneHost &&
        Device.Nearby &&
        (Device.Account || Device.LanShare || Device.TrustedLanDirect);
    final DirectReady =
        Device.Trusted ||
        Device.Account ||
        (Device.TrustedLanDirect && Device.Nearby) ||
        DirectPhoneHost;
    final CanConnect =
        View.CanConnect &&
        !Model.Busy('device-${Device.Id}') &&
        (!Device.Account || Device.CanOpen);
    final ConnectLabel = Device.PhoneHost
        ? '连接手机'
        : (DirectReady ? '连接桌面' : '配对');

    return Column(
      crossAxisAlignment: CrossAxisAlignment.stretch,
      children: [
        WinUiSurface(
          Radius: 12,
          Child: LayoutBuilder(
            builder: (Context, Bounds) {
              final BannerHeight = (Bounds.maxWidth * 9 / 16).clamp(
                180.0,
                344.0,
              );
              return SizedBox(
                height: BannerHeight,
                child: Stack(
                  fit: StackFit.expand,
                  children: [
                    const RepaintBoundary(child: DesktopCoverWallpaper()),
                    const DecoratedBox(
                      decoration: BoxDecoration(
                        gradient: LinearGradient(
                          begin: Alignment.topCenter,
                          end: Alignment.bottomCenter,
                          colors: [
                            Color(0x00000000),
                            Color(0x14000000),
                            Color(0x76081426),
                          ],
                          stops: [0.0, 0.56, 1.0],
                        ),
                      ),
                    ),
                    Align(
                      alignment: Alignment.bottomCenter,
                      child: Padding(
                        padding: const EdgeInsets.only(bottom: 24),
                        child: CoverConnectButton(
                          Label: ConnectLabel,
                          OnPressed: CanConnect
                              ? () => Manage(Device, 'connect')
                              : null,
                        ),
                      ),
                    ),
                  ],
                ),
              );
            },
          ),
        ),
        CommandIssue(Model, 'device-${Device.Id}'),
        if (Device.PhoneHost) ...[
          const SizedBox(height: 16),
          _PhoneActivationCard(Model: Model, View: View, Device: Device),
        ],
        if (View.SupportsHosting && !Device.PhoneHost) ...[
          const SizedBox(height: 16),
          LocalHostStrip(View: View, Receive: Receive),
        ],
      ],
    );
  }
}

/// 手机被控设备专属真息屏激活卡片：直接挂载在对应手机页面上，按 IP 与型号定向激活。
class _PhoneActivationCard extends StatelessWidget {
  const _PhoneActivationCard({
    required this.Model,
    required this.View,
    required this.Device,
  });

  final WorkspaceController Model;
  final WorkspaceSnapshot View;
  final RemoteDevice Device;

  @override
  Widget build(BuildContext Context) {
    final T = FluentTokens.FromContext(Context);
    final AreaKey = 'phoneActivate-${Device.Id}';
    final Busy = Model.Busy(AreaKey);
    final Ready = Device.PhoneReady;
    final StatusText = View.Status.trim();
    final ShowSuccessHint =
        StatusText.startsWith('已激活') &&
        (StatusText.contains(Device.Address) ||
            StatusText.contains(Device.Name));

    return Column(
      crossAxisAlignment: CrossAxisAlignment.stretch,
      children: [
        WinUiSurface(
          PaddingValue: const EdgeInsets.symmetric(
            horizontal: 18,
            vertical: 15,
          ),
          Child: Row(
            children: [
              Icon(
                fluent.FluentIcons.cell_phone,
                size: 22,
                color: Ready ? T.Success : T.Accent,
              ),
              const SizedBox(width: 14),
              Expanded(
                child: Column(
                  crossAxisAlignment: CrossAxisAlignment.start,
                  children: [
                    Row(
                      children: [
                        Flexible(
                          child: Text(
                            '${Device.Name} · 真息屏引擎',
                            maxLines: 1,
                            overflow: TextOverflow.ellipsis,
                            style: TextStyle(
                              fontSize: 14,
                              fontWeight: FontWeight.w600,
                              color: T.Ink,
                            ),
                          ),
                        ),
                        const SizedBox(width: 8),
                        WinUiStatusBadge(
                          Label: Ready ? '已就绪' : '待首次激活',
                          Active: Ready,
                        ),
                      ],
                    ),
                    const SizedBox(height: 4),
                    Text(
                      Ready
                          ? '真息屏引擎已在本机后台常驻（${Device.Address}），可直接拔线局域网免批息屏远控'
                          : '请将 ${Device.Name}（${Device.Address}）接入 USB 并允许调试，点击右侧按钮定向激活后即可拔线无线使用',
                      style: TextStyle(fontSize: 12, color: T.InkSecondary),
                    ),
                  ],
                ),
              ),
              const SizedBox(width: 12),
              WinUiButton(
                Label: Busy
                    ? '正在激活…'
                    : (Ready ? '重新激活此手机' : '一键激活此手机'),
                Accent: !Ready,
                Subtle: Ready,
                Compact: true,
                OnPressed: Busy
                    ? null
                    : () => Model.Run(AreaKey, 'activatePhoneHost', {
                        'id': Device.Id,
                        'address': Device.Address,
                        'name': Device.Name,
                      }),
              ),
            ],
          ),
        ),
        if (ShowSuccessHint) ...[
          const SizedBox(height: 8),
          InlineNotice(
            StatusText,
            IconValue: Icons.check_circle_outline,
          ),
        ],
        CommandIssue(Model, AreaKey),
      ],
    );
  }
}

/// 封面主按钮：半透明亚克力磨砂胶囊。
class CoverConnectButton extends StatelessWidget {
  const CoverConnectButton({
    super.key,
    required this.Label,
    required this.OnPressed,
  });

  final String Label;
  final VoidCallback? OnPressed;

  @override
  Widget build(BuildContext Context) {
    final Disabled = OnPressed == null;
    return Semantics(
      container: true,
      button: true,
      enabled: !Disabled,
      label: Label,
      onTap: OnPressed,
      excludeSemantics: true,
      child: fluent.HoverButton(
        semanticLabel: Label,
        onPressed: OnPressed,
        builder: (Context, States) {
          final Bg = Disabled
              ? const Color(0x8A1C2738)
              : States.isPressed
              ? const Color(0xE00B264D)
              : States.isHovered
              ? const Color(0xCC0D2E5E)
              : const Color(0xB40A1F3D);
          return RepaintBoundary(
            child: AnimatedContainer(
              duration: const Duration(milliseconds: 110),
              curve: Curves.easeOutCubic,
              padding: const EdgeInsets.symmetric(horizontal: 26, vertical: 10),
              decoration: BoxDecoration(
                color: Bg,
                borderRadius: BorderRadius.circular(999),
                border: Border.all(
                  color: Colors.white.withValues(
                    alpha: States.isHovered ? 0.56 : 0.34,
                  ),
                ),
                boxShadow: const [
                  BoxShadow(
                    color: Color(0x40040B18),
                    blurRadius: 16,
                    offset: Offset(0, 6),
                  ),
                ],
              ),
              child: Row(
                mainAxisSize: MainAxisSize.min,
                children: [
                  Text(
                    Label,
                    style: TextStyle(
                      fontSize: 15,
                      fontWeight: FontWeight.w400,
                      color: Disabled ? Colors.white60 : Colors.white,
                    ),
                  ),
                  const SizedBox(width: 8),
                  SizedBox(
                    width: 14,
                    height: 14,
                    child: CustomPaint(
                      painter: _ArrowPainter(
                        Disabled ? Colors.white60 : Colors.white,
                      ),
                    ),
                  ),
                ],
              ),
            ),
          );
        },
      ),
    );
  }
}

class _ArrowPainter extends CustomPainter {
  const _ArrowPainter(this.ColorValue);
  final Color ColorValue;

  @override
  void paint(Canvas CanvasValue, Size SizeValue) {
    final Stroke = Paint()
      ..color = ColorValue
      ..style = PaintingStyle.stroke
      ..strokeWidth = 1.6
      ..strokeCap = StrokeCap.round
      ..strokeJoin = StrokeJoin.round;
    final MidY = SizeValue.height / 2;
    final PathValue = Path()
      ..moveTo(2, MidY)
      ..lineTo(SizeValue.width - 2.5, MidY)
      ..moveTo(SizeValue.width - 6.5, MidY - 4)
      ..lineTo(SizeValue.width - 2.2, MidY)
      ..lineTo(SizeValue.width - 6.5, MidY + 4);
    CanvasValue.drawPath(PathValue, Stroke);
  }

  @override
  bool shouldRepaint(covariant _ArrowPainter Old) =>
      Old.ColorValue != ColorValue;
}

/// Windows 11 原生默认 Bloom 壁纸（自动跟随浅色 img0.jpg / 深色 img19.jpg 切换，缺失时平滑回退）。
class DesktopCoverWallpaper extends StatelessWidget {
  const DesktopCoverWallpaper({super.key});

  static final File? _LightWallpaper = _FindWindowsWallpaper(false);
  static final File? _DarkWallpaper = _FindWindowsWallpaper(true);

  static File? _FindWindowsWallpaper(bool Dark) {
    if (!Platform.isWindows) return null;
    final Root = Platform.environment['SystemRoot'] ?? r'C:\Windows';
    final Primary = File(
      '$Root\\Web\\Wallpaper\\Windows\\${Dark ? 'img19.jpg' : 'img0.jpg'}',
    );
    if (Primary.existsSync()) return Primary;
    final Fallback = File('$Root\\Web\\Wallpaper\\Windows\\img0.jpg');
    return Fallback.existsSync() ? Fallback : null;
  }

  @override
  Widget build(BuildContext Context) {
    final Dark = Theme.of(Context).brightness == Brightness.dark;
    final Dpr = MediaQuery.devicePixelRatioOf(Context);
    final TargetCacheWidth = (800 * Dpr).round().clamp(800, 1440);
    final SystemFile = Dark ? _DarkWallpaper : _LightWallpaper;
    final Widget Layer = SystemFile != null
        ? Image.file(
            SystemFile,
            key: ValueKey('win-wallpaper-$Dark'),
            fit: BoxFit.cover,
            cacheWidth: TargetCacheWidth,
            gaplessPlayback: true,
            excludeFromSemantics: true,
            errorBuilder: (_, _, _) => _FallbackCover(Dark),
          )
        : _FallbackCover(Dark);

    return Stack(
      fit: StackFit.expand,
      children: [
        DecoratedBox(
          decoration: BoxDecoration(
            gradient: LinearGradient(
              begin: Alignment.topLeft,
              end: Alignment.bottomRight,
              colors: Dark
                  ? const [
                      Color(0xFF061124),
                      Color(0xFF0A2A66),
                      Color(0xFF040B18),
                    ]
                  : const [
                      Color(0xFFBBDDF4),
                      Color(0xFF2874C8),
                      Color(0xFF0D356B),
                    ],
            ),
          ),
        ),
        AnimatedSwitcher(
          duration: const Duration(milliseconds: 220),
          child: SizedBox.expand(key: ValueKey(Dark), child: Layer),
        ),
      ],
    );
  }

  Widget _FallbackCover(bool Dark) => Stack(
    fit: StackFit.expand,
    children: [
      Image.asset(
        'assets/desktop/workspace-cover.webp',
        fit: BoxFit.cover,
        excludeFromSemantics: true,
        errorBuilder: (_, _, _) => const SizedBox.shrink(),
      ),
      if (Dark) const ColoredBox(color: Color(0x55061020)),
    ],
  );
}
