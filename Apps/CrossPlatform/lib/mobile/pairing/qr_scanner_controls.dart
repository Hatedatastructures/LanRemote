part of 'qr_scanner_page.dart';

class _FrostedCircleButton extends StatelessWidget {
  const _FrostedCircleButton({
    required this.TooltipText,
    required this.OnTap,
    required this.Child,
  });

  final String TooltipText;
  final VoidCallback OnTap;
  final Widget Child;

  @override
  Widget build(BuildContext Context) => Tooltip(
    message: TooltipText,
    child: ClipOval(
      child: BackdropFilter(
        filter: ImageFilter.blur(sigmaX: 16, sigmaY: 16),
        child: Material(
          color: Colors.black.withValues(alpha: 0.34),
          shape: CircleBorder(
            side: BorderSide(
              color: Colors.white.withValues(alpha: 0.16),
              width: 0.7,
            ),
          ),
          child: InkWell(
            onTap: OnTap,
            customBorder: const CircleBorder(),
            child: SizedBox(width: 42, height: 42, child: Center(child: Child)),
          ),
        ),
      ),
    ),
  );
}

class _FrostedPillButton extends StatelessWidget {
  const _FrostedPillButton({required this.Label, required this.OnTap});

  final String Label;
  final VoidCallback OnTap;

  @override
  Widget build(BuildContext Context) => ClipRRect(
    borderRadius: BorderRadius.circular(999),
    child: BackdropFilter(
      filter: ImageFilter.blur(sigmaX: 16, sigmaY: 16),
      child: Material(
        color: Colors.black.withValues(alpha: 0.34),
        shape: StadiumBorder(
          side: BorderSide(
            color: Colors.white.withValues(alpha: 0.16),
            width: 0.7,
          ),
        ),
        child: InkWell(
          onTap: OnTap,
          borderRadius: BorderRadius.circular(999),
          child: Padding(
            padding: const EdgeInsets.symmetric(horizontal: 14, vertical: 9),
            child: Text(
              Label,
              style: const TextStyle(
                color: Colors.white,
                fontSize: 13.5,
                fontWeight: FontWeight.w500,
              ),
            ),
          ),
        ),
      ),
    ),
  );
}

class _FrostedHintPill extends StatelessWidget {
  const _FrostedHintPill({
    super.key,
    required this.TextValue,
    this.AccentColor,
    this.Compact = false,
  });

  final String TextValue;
  final Color? AccentColor;
  final bool Compact;

  @override
  Widget build(BuildContext Context) => ClipRRect(
    borderRadius: BorderRadius.circular(999),
    child: BackdropFilter(
      filter: ImageFilter.blur(sigmaX: 14, sigmaY: 14),
      child: Container(
        padding: EdgeInsets.symmetric(
          horizontal: Compact ? 12 : 16,
          vertical: Compact ? 5 : 8,
        ),
        decoration: BoxDecoration(
          color: Colors.black.withValues(alpha: 0.42),
          borderRadius: BorderRadius.circular(999),
          border: Border.all(
            color: (AccentColor ?? Colors.white).withValues(
              alpha: AccentColor != null ? 0.45 : 0.14,
            ),
            width: 0.8,
          ),
        ),
        child: Text(
          TextValue,
          textAlign: TextAlign.center,
          style: TextStyle(
            color: AccentColor ?? Colors.white.withValues(alpha: 0.92),
            fontSize: Compact ? 12.5 : 13,
            fontWeight: FontWeight.w500,
          ),
        ),
      ),
    ),
  );
}

class _ScannerActionControl extends StatelessWidget {
  const _ScannerActionControl({
    required this.IconDataValue,
    required this.Label,
    required this.Active,
    required this.ActiveColor,
    required this.Enabled,
    required this.OnTap,
  });

  final IconData IconDataValue;
  final String Label;
  final bool Active;
  final Color ActiveColor;
  final bool Enabled;
  final VoidCallback OnTap;

  @override
  Widget build(BuildContext Context) => Opacity(
    opacity: Enabled ? 1.0 : 0.4,
    child: GestureDetector(
      onTap: Enabled ? OnTap : null,
      child: Column(
        mainAxisSize: MainAxisSize.min,
        children: [
          ClipOval(
            child: BackdropFilter(
              filter: ImageFilter.blur(sigmaX: 16, sigmaY: 16),
              child: AnimatedContainer(
                duration: const Duration(milliseconds: 200),
                width: 54,
                height: 54,
                decoration: BoxDecoration(
                  shape: BoxShape.circle,
                  color: Active
                      ? ActiveColor.withValues(alpha: 0.24)
                      : Colors.black.withValues(alpha: 0.36),
                  border: Border.all(
                    color: Active
                        ? ActiveColor.withValues(alpha: 0.72)
                        : Colors.white.withValues(alpha: 0.18),
                    width: 1.0,
                  ),
                ),
                child: Icon(
                  IconDataValue,
                  color: Active ? ActiveColor : Colors.white,
                  size: 24,
                ),
              ),
            ),
          ),
          const SizedBox(height: 7),
          Text(
            Label,
            style: TextStyle(
              color: Active
                  ? ActiveColor
                  : Colors.white.withValues(alpha: 0.84),
              fontSize: 12,
              fontWeight: FontWeight.w500,
              shadows: const [
                Shadow(color: Color(0x88000000), blurRadius: 6),
              ],
            ),
          ),
        ],
      ),
    ),
  );
}

class _CameraErrorFallback extends StatelessWidget {
  const _CameraErrorFallback({
    required this.AllowManualSwitch,
    required this.OnManual,
  });

  final bool AllowManualSwitch;
  final VoidCallback OnManual;

  @override
  Widget build(BuildContext Context) => Center(
    child: Padding(
      padding: const EdgeInsets.symmetric(horizontal: 32),
      child: Column(
        mainAxisSize: MainAxisSize.min,
        children: [
          Icon(
            Icons.videocam_off_rounded,
            size: 42,
            color: Colors.white.withValues(alpha: 0.65),
          ),
          const SizedBox(height: 14),
          const Text(
            '无法打开相机',
            style: TextStyle(
              color: Colors.white,
              fontSize: 16,
              fontWeight: FontWeight.w600,
            ),
          ),
          const SizedBox(height: 6),
          Text(
            '请在系统权限中允许相机访问，或改用手动输入添加码。',
            textAlign: TextAlign.center,
            style: TextStyle(
              color: Colors.white.withValues(alpha: 0.68),
              fontSize: 13.5,
            ),
          ),
          if (AllowManualSwitch) ...[
            const SizedBox(height: 18),
            FilledButton(
              onPressed: OnManual,
              child: const Text('改为手动输入'),
            ),
          ],
        ],
      ),
    ),
  );
}
