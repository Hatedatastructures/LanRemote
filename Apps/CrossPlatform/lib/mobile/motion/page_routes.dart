import 'package:material_ui/material_ui.dart';

/// 120Hz 顺滑横向推进路由（进出双向临界阻尼减速 + 柔和边缘景深，零抽搐、零闪跳）。
Route<T> ColorOsPageRoute<T>(WidgetBuilder Builder) => PageRouteBuilder<T>(
  transitionDuration: const Duration(milliseconds: 300),
  reverseTransitionDuration: const Duration(milliseconds: 260),
  maintainState: true,
  pageBuilder: (Context, _, __) => Builder(Context),
  transitionsBuilder: _BuildSlideTransition,
);

/// 全屏沉浸式远控桌面专用转场（阻尼缩放淡入淡出，底层主页全程常驻零黑闪、零抽搐）。
Route<T> ColorOsDesktopPageRoute<T>(WidgetBuilder Builder) =>
    PageRouteBuilder<T>(
      transitionDuration: const Duration(milliseconds: 280),
      reverseTransitionDuration: const Duration(milliseconds: 230),
      maintainState: true,
      opaque: false,
      pageBuilder: (Context, _, __) => Builder(Context),
      transitionsBuilder: (Context, Primary, _, Child) {
        if (MediaQuery.disableAnimationsOf(Context)) return Child;
        const Forward = Cubic(0.22, 1.0, 0.36, 1.0);
        final CurveValue = Primary.status == AnimationStatus.reverse
            ? Forward.flipped
            : Forward;
        final Curved = Primary.drive(CurveTween(curve: CurveValue));
        final ScaleAnim = Curved.drive(Tween<double>(begin: 0.94, end: 1.0));
        return FadeTransition(
          opacity: Curved,
          child: ScaleTransition(scale: ScaleAnim, child: Child),
        );
      },
    );

/// 用于 Navigator.pages 的 120Hz 顺滑横向推进 Page（动态跟随 settings.Child 重建，零掉帧、零闪跳）。
class ColorOsTransitionPage<T> extends Page<T> {
  const ColorOsTransitionPage({required this.Child, super.key, super.name});

  final Widget Child;

  @override
  Route<T> createRoute(BuildContext Context) => _ColorOsPageRoute<T>(this);
}

class _ColorOsPageRoute<T> extends PageRoute<T> {
  _ColorOsPageRoute(ColorOsTransitionPage<T> PageValue)
    : super(settings: PageValue);

  ColorOsTransitionPage<T> get _Page => settings as ColorOsTransitionPage<T>;

  @override
  bool get maintainState => true;

  @override
  Color? get barrierColor => null;

  @override
  String? get barrierLabel => null;

  @override
  Duration get transitionDuration => const Duration(milliseconds: 300);

  @override
  Duration get reverseTransitionDuration => const Duration(milliseconds: 260);

  @override
  Widget buildPage(
    BuildContext Context,
    Animation<double> Primary,
    Animation<double> Secondary,
  ) => _Page.Child;

  @override
  Widget buildTransitions(
    BuildContext Context,
    Animation<double> Primary,
    Animation<double> Secondary,
    Widget Child,
  ) => _BuildSlideTransition(Context, Primary, Secondary, Child);
}

Widget _BuildSlideTransition(
  BuildContext Context,
  Animation<double> Primary,
  Animation<double> Secondary,
  Widget Child,
) {
  if (MediaQuery.disableAnimationsOf(Context)) return Child;
  const FluidCurve = Cubic(0.22, 1.0, 0.36, 1.0);
  // 关键：返回（reverse）时必须翻转曲线，确保离场同样是“初速干脆、尾段丝滑阻尼减速”，彻底杜绝卡顿后突然甩出抽搐。
  final InCurve = Primary.status == AnimationStatus.reverse
      ? FluidCurve.flipped
      : FluidCurve;
  final OutCurve = Secondary.status == AnimationStatus.reverse
      ? FluidCurve.flipped
      : FluidCurve;

  final SlideIn = Primary.drive(
    Tween<Offset>(
      begin: const Offset(1.0, 0.0),
      end: Offset.zero,
    ).chain(CurveTween(curve: InCurve)),
  );
  final SlideOut = Secondary.drive(
    Tween<Offset>(
      begin: Offset.zero,
      end: const Offset(-0.20, 0.0),
    ).chain(CurveTween(curve: OutCurve)),
  );
  final DimOut = Secondary.drive(
    Tween<double>(begin: 0.0, end: 0.14).chain(CurveTween(curve: OutCurve)),
  );

  return SlideTransition(
    position: SlideOut,
    child: SlideTransition(
      position: SlideIn,
      child: AnimatedBuilder(
        animation: DimOut,
        builder: (_, Content) => DimOut.value <= 0.002
            ? Content!
            : Stack(
                fit: StackFit.passthrough,
                children: [
                  Content!,
                  Positioned.fill(
                    child: IgnorePointer(
                      child: ColoredBox(
                        color: Colors.black.withValues(alpha: DimOut.value),
                      ),
                    ),
                  ),
                ],
              ),
        child: Child,
      ),
    ),
  );
}
