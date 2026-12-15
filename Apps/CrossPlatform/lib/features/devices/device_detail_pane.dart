import 'dart:io' show File, Platform;

import 'package:fluent_ui/fluent_ui.dart' as fluent;
import 'package:flutter_svg/flutter_svg.dart' show SvgPicture;
import 'package:material_ui/material_ui.dart';

import '../../winui3_controls.dart';
import '../../workspace.dart';
import '../../workspace_controller.dart';
import '../../workspace_icons.dart';
import '../../workspace_pages.dart';
import '../../workspace_widgets.dart';
import 'android_display_name.dart';

bool _IsTablet(RemoteDevice Device) {
  final Model = AndroidDisplayName(Device.ActivationName);
  return Device.System.toLowerCase().contains('tablet') ||
      Model.contains('平板') ||
      Device.Name.contains('平板') ||
      RegExp(
        r'\b(?:pad|tablet|galaxy tab)\b',
        caseSensitive: false,
      ).hasMatch(Model);
}

class DeviceCenterpiecePane extends StatelessWidget {
  const DeviceCenterpiecePane({
    super.key,
    required this.Model,
    required this.View,
    required this.Device,
    required this.Manage,
    this.Session,
  });

  final WorkspaceController Model;
  final WorkspaceSnapshot View;
  final RemoteDevice Device;
  final DeviceAction Manage;
  final Widget? Session;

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
    final ConnectLabel = !DirectReady
        ? '配对'
        : Device.PhoneHost
        ? (_IsTablet(Device) ? '连接平板' : '连接手机')
        : '进入桌面';

    return Column(
      crossAxisAlignment: CrossAxisAlignment.stretch,
      children: [
        WinUiSurface(
          Radius: 12,
          Child: LayoutBuilder(
            builder: (Context, Bounds) {
              final BaseLimit = View.Ready && Session == null ? 284.0 : 344.0;
              final Extra = (MediaQuery.sizeOf(Context).height - 584).clamp(
                0.0,
                820.0,
              );
              final Limit = BaseLimit + Extra;
              return SizedBox(
                height: (Bounds.maxWidth * 9 / 16).clamp(180.0, Limit),
                child: Stack(
                  fit: StackFit.expand,
                  children: [
                    RepaintBoundary(
                      child:
                          Device.PhoneHost ||
                              Device.System.toLowerCase().startsWith('android')
                          ? const _AndroidCover()
                          : const DesktopCoverWallpaper(),
                    ),
                    if (View.Ready && Session != null) ...[
                      const _CoverShade(),
                      Positioned(
                        left: 18,
                        right: 18,
                        bottom: 16,
                        child: Session!,
                      ),
                    ] else if (!View.Ready)
                      _CoverAction(
                        Label: ConnectLabel,
                        Name: Device.Name,
                        OnPressed: CanConnect
                            ? () => Manage(Device, 'connect')
                            : null,
                      ),
                  ],
                ),
              );
            },
          ),
        ),
        CommandIssue(Model, 'device-${Device.Id}'),
        if (Device.PhoneHost) CommandIssue(Model, 'phoneActivate-${Device.Id}'),
      ],
    );
  }
}

/// 设备标题栏的息屏入口。展开只显示状态，明确选择 USB 操作后才提交。
class PhoneActivationButton extends StatelessWidget {
  const PhoneActivationButton({
    super.key,
    required this.Model,
    required this.Device,
    required this.Compact,
  });

  final WorkspaceController Model;
  final RemoteDevice Device;
  final bool Compact;

  @override
  Widget build(BuildContext Context) {
    final T = FluentTokens.FromContext(Context);
    final Area = 'phoneActivate-${Device.Id}';
    final Busy = Model.Busy(Area);
    final Ready = Device.PhoneReady;
    final Glyph = _IsTablet(Device)
        ? WorkspaceSymbols.Tablet
        : WorkspaceSymbols.Smartphone;
    final Label = Busy
        ? '正在激活'
        : Ready
        ? '息屏已就绪'
        : '息屏待激活';
    return PopupMenuButton<String>(
      key: const ValueKey('phone-activation-menu'),
      enabled: !Busy,
      tooltip: Label,
      position: PopupMenuPosition.under,
      offset: const Offset(0, 4),
      color: T.CardBg,
      surfaceTintColor: Colors.transparent,
      elevation: 4,
      shape: RoundedRectangleBorder(
        borderRadius: BorderRadius.circular(8),
        side: BorderSide(color: T.CardStroke),
      ),
      constraints: const BoxConstraints.tightFor(width: 244),
      menuPadding: const EdgeInsets.symmetric(vertical: 5),
      borderRadius: BorderRadius.circular(6),
      onSelected: (_) => Model.Run(Area, 'activatePhoneHost', {
        'id': Device.Id,
        'address': Device.Address,
        'name': Device.ActivationName,
      }),
      itemBuilder: (_) => [
        PopupMenuItem<String>(
          enabled: false,
          padding: const EdgeInsets.symmetric(horizontal: 14, vertical: 8),
          child: Column(
            crossAxisAlignment: CrossAxisAlignment.start,
            children: [
              Text(
                Label,
                style: TextStyle(
                  color: T.Ink,
                  fontSize: 14,
                  fontWeight: FontWeight.w600,
                ),
              ),
              const SizedBox(height: 5),
              Text(
                Ready
                    ? '可以直接连接。仅在需要重新激活时连接 USB 并允许调试。'
                    : '请用 USB 连接这台设备，并在设备上允许 USB 调试。',
                style: TextStyle(
                  color: T.InkSecondary,
                  fontSize: 12,
                  height: 1.5,
                ),
              ),
            ],
          ),
        ),
        const PopupMenuDivider(height: 7),
        PopupMenuItem<String>(
          value: 'activate',
          height: 36,
          child: Row(
            children: [
              WorkspaceIcon(
                Ready ? WorkspaceSymbols.RefreshCw : Glyph,
                SizeValue: 15,
                ColorValue: T.Ink,
              ),
              const SizedBox(width: 10),
              Expanded(
                child: Text(
                  Ready ? '重新激活' : '通过 USB 激活',
                  style: TextStyle(color: T.Ink, fontSize: 13),
                ),
              ),
            ],
          ),
        ),
      ],
      child: Padding(
        padding: const EdgeInsets.symmetric(horizontal: 8),
        child: SizedBox(
          height: 32,
          child: Row(
            mainAxisSize: MainAxisSize.min,
            children: [
              if (Busy)
                const SizedBox.square(
                  dimension: 16,
                  child: CircularProgressIndicator(strokeWidth: 1.5),
                )
              else
                Stack(
                  clipBehavior: Clip.none,
                  children: [
                    WorkspaceIcon(Glyph, SizeValue: 17, ColorValue: T.Ink),
                    if (Ready)
                      Positioned(
                        right: -1,
                        bottom: -1,
                        child: Container(
                          width: 8,
                          height: 8,
                          decoration: BoxDecoration(
                            shape: BoxShape.circle,
                            color: T.Success,
                            border: Border.all(color: T.CardBg, width: 1.4),
                          ),
                        ),
                      ),
                  ],
                ),
              if (!Compact) ...[
                const SizedBox(width: 7),
                Text(
                  Busy
                      ? '激活中'
                      : Ready
                      ? '息屏'
                      : '激活息屏',
                  style: TextStyle(fontSize: 13, color: T.Ink),
                ),
                const SizedBox(width: 6),
                RotatedBox(
                  quarterTurns: 1,
                  child: WorkspaceIcon(
                    WorkspaceSymbols.ChevronRight,
                    SizeValue: 12,
                    ColorValue: T.InkSecondary,
                  ),
                ),
              ],
            ],
          ),
        ),
      ),
    );
  }
}

class _AndroidCover extends StatelessWidget {
  const _AndroidCover();

  @override
  Widget build(BuildContext Context) {
    final Dark = Theme.of(Context).brightness == Brightness.dark;
    return ColoredBox(
      color: Dark ? const Color(0xff091c45) : const Color(0xff1460c4),
      child: SvgPicture.asset(
        Dark
            ? 'assets/desktop/android-cover-dark.svg'
            : 'assets/desktop/android-cover-light.svg',
        key: const ValueKey('android-device-cover'),
        fit: BoxFit.cover,
        excludeFromSemantics: true,
      ),
    );
  }
}

class _CoverShade extends StatelessWidget {
  const _CoverShade();

  @override
  Widget build(BuildContext Context) => const DecoratedBox(
    decoration: BoxDecoration(
      gradient: LinearGradient(
        begin: Alignment.topCenter,
        end: Alignment.bottomCenter,
        colors: [Color(0x00081426), Color(0xCF081426)],
        stops: [.56, 1],
      ),
    ),
  );
}

/// 整个封面只提供一个操作。会话就绪后由会话控件独占命中区域。
class _CoverAction extends StatelessWidget {
  const _CoverAction({
    required this.Label,
    required this.Name,
    required this.OnPressed,
  });

  final String Label, Name;
  final VoidCallback? OnPressed;

  @override
  Widget build(BuildContext Context) {
    final Enabled = OnPressed != null;
    final Speed = MediaQuery.disableAnimationsOf(Context)
        ? Duration.zero
        : const Duration(milliseconds: 140);
    return Semantics(
      key: const ValueKey('device-cover-action'),
      container: true,
      button: true,
      enabled: Enabled,
      label: '$Label，$Name',
      onTap: OnPressed,
      excludeSemantics: true,
      child: fluent.HoverButton(
        onPressed: OnPressed,
        cursor: Enabled ? SystemMouseCursors.click : SystemMouseCursors.basic,
        builder: (Context, States) {
          final Highlight =
              Enabled &&
              (States.isHovered || States.isFocused || States.isPressed);
          return Stack(
            fit: StackFit.expand,
            children: [
              AnimatedContainer(
                duration: Speed,
                decoration: BoxDecoration(
                  color: States.isPressed ? Colors.black12 : Colors.transparent,
                  borderRadius: BorderRadius.circular(12),
                  border: Border.all(
                    width: 2,
                    color: States.isFocused
                        ? FluentTokens.FromContext(Context).Accent
                        : Colors.transparent,
                  ),
                ),
              ),
              AnimatedOpacity(
                opacity: Highlight ? 1 : 0,
                curve: Curves.easeOutCubic,
                duration: Speed,
                child: Padding(
                  padding: const EdgeInsets.fromLTRB(16, 0, 16, 20),
                  child: Align(
                    alignment: Alignment.bottomCenter,
                    child: Row(
                      key: const ValueKey('cover-connect-label'),
                      mainAxisSize: MainAxisSize.min,
                      children: [
                        Flexible(
                          child: Text(
                            Label,
                            maxLines: 1,
                            overflow: TextOverflow.ellipsis,
                            style: const TextStyle(
                              fontSize: 16,
                              height: 1.4,
                              fontWeight: FontWeight.w400,
                              color: Colors.white,
                              shadows: [
                                Shadow(
                                  color: Color(0x9904142e),
                                  blurRadius: 5,
                                  offset: Offset(0, 1),
                                ),
                              ],
                            ),
                          ),
                        ),
                        const SizedBox(width: 16),
                        const CustomPaint(
                          size: Size(19, 14),
                          painter: _EnterArrow(),
                        ),
                      ],
                    ),
                  ),
                ),
              ),
            ],
          );
        },
      ),
    );
  }
}

class _EnterArrow extends CustomPainter {
  const _EnterArrow();

  @override
  void paint(Canvas CanvasValue, Size SizeValue) {
    final Pen = Paint()
      ..color = Colors.white
      ..style = PaintingStyle.stroke
      ..strokeWidth = 1.25
      ..strokeCap = StrokeCap.round
      ..strokeJoin = StrokeJoin.round;
    final Y = SizeValue.height / 2;
    final End = SizeValue.width - 1;
    CanvasValue.drawPath(
      Path()
        ..moveTo(1, Y)
        ..lineTo(End, Y)
        ..moveTo(End - 5, Y - 5)
        ..lineTo(End, Y)
        ..lineTo(End - 5, Y + 5),
      Pen,
    );
  }

  @override
  bool shouldRepaint(_EnterArrow Old) => false;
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
