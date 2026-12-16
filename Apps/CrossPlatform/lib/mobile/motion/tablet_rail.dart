import 'package:material_ui/material_ui.dart';

import 'tab_bar.dart';

class ColorOsTabletRail extends LiquidGlassTabBar {
  const ColorOsTabletRail({
    super.key,
    required super.Items,
    required super.SelectedIndex,
    required super.OnSelected,
  }) : super(Direction: Axis.vertical);
}
