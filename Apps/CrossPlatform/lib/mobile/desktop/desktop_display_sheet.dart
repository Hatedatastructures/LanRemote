part of 'desktop_page.dart';

extension _DesktopDisplaySheet on _MobileDesktopPageState {
  /// 横屏采用右侧毛玻璃滑出抽屉，竖屏自适应底部圆角面板，内置清晰 W × H 分辨率列表与独立虚拟屏切换。
  Future<void> _ShowControlPanel() async {
    if (_PanelOpen || _Pip || _ToolOpen || _Exiting) return;
    _Group = _ControlGroup.Input;
    _ReleaseNativeInput();
    final Epoch = _Epoch;
    _PanelOpen = true;
    _HideKeyboard();
    var OpenKeyboard = false;
    HapticCue.Tap();
    _HudIdleTimer?.cancel();
    // 面板有独立路由，使用当前主题并跟随会话方向。
    try {
      OpenKeyboard =
          await showGeneralDialog<bool>(
            context: context,
            barrierDismissible: true,
            barrierLabel: '关闭控制面板',
            barrierColor: const Color(0x200D223B),
            transitionDuration: MediaQuery.disableAnimationsOf(context)
                ? Duration.zero
                : const Duration(milliseconds: 200),
            pageBuilder: (DialogCtx, AnimationValue, _) {
              final Panel = Builder(
                builder: (PanelCtx) {
                  final SizeValue = MediaQuery.sizeOf(PanelCtx);
                  final Wide = SizeValue.width > SizeValue.height;
                  final Reduced = MediaQuery.disableAnimationsOf(PanelCtx);
                  final Roomy = Wide && SizeValue.height >= 460;
                  final Gap = Roomy ? 18.0 : 8.0;
                  final Shape = BorderRadius.circular(Roomy ? 26 : 22);
                  final Style = SessionStyle.of(PanelCtx);
                  return SafeArea(
                    minimum: EdgeInsets.all(Gap),
                    child: Align(
                      alignment: Wide
                          ? Alignment.topRight
                          : Alignment.bottomCenter,
                      child: SlideTransition(
                        position: AnimationValue.drive(
                          Tween<Offset>(
                            begin: Wide
                                ? const Offset(1.1, 0)
                                : const Offset(0, 1.1),
                            end: Offset.zero,
                          ).chain(CurveTween(curve: Curves.easeOutCubic)),
                        ),
                        child: ConstrainedBox(
                          constraints: BoxConstraints(
                            maxWidth: _PanelWidth(SizeValue),
                            maxHeight: Wide
                                ? SizeValue.height
                                : SizeValue.height * .86,
                          ),
                          child: Theme(
                            data: Style.PanelTheme(Theme.of(PanelCtx)),
                            child: DecoratedBox(
                              decoration: BoxDecoration(
                                borderRadius: Shape,
                                boxShadow: const [
                                  BoxShadow(
                                    color: Color(0x260D203A),
                                    blurRadius: 26,
                                    offset: Offset(0, 3),
                                  ),
                                ],
                              ),
                              child: ClipRRect(
                                borderRadius: Shape,
                                child: BackdropFilter(
                                  filter: ImageFilter.blur(
                                    sigmaX: 10,
                                    sigmaY: 10,
                                  ),
                                  child: Material(
                                    color: Style.Panel,
                                    child: AnimatedSize(
                                      duration: Reduced
                                          ? Duration.zero
                                          : const Duration(milliseconds: 190),
                                      alignment: Wide
                                          ? Alignment.topCenter
                                          : Alignment.bottomCenter,
                                      curve: Curves.easeOutCubic,
                                      child: _BuildControlPanelBody(
                                        PanelCtx,
                                        IsDrawer: Wide,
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
                  );
                },
              );
              return Platform.isAndroid
                  ? SessionViewport(Landscape: _Landscape, Child: Panel)
                  : Panel;
            },
          ) ==
          true;
    } finally {
      if (mounted) {
        _SetState(() {
          _PanelOpen = false;
          if (OpenKeyboard && _CanInput && _VideoLive && Epoch == _Epoch) {
            _InlineIme = true;
          }
        });
        _TouchHud();
      }
    }
  }

  Widget _BuildQuickActionButton({
    required IconData IconValue,
    required String Label,
    required VoidCallback? OnTap,
    bool Active = false,
    String? DisabledNote,
  }) {
    final Enabled = OnTap != null;
    final Inline = _Group == _ControlGroup.Input && _Viewing;
    final IconTone = !Enabled ? _Colors.Disabled : _Colors.Accent;
    return Material(
      color: Active ? _Colors.Selected : _Colors.Surface,
      borderRadius: BorderRadius.circular(17),
      clipBehavior: Clip.antiAlias,
      child: InkWell(
        onTap: OnTap,
        child: Padding(
          padding: EdgeInsets.symmetric(
            vertical: Inline ? 13 : 14,
            horizontal: 4,
          ),
          child: Inline
              ? Row(
                  mainAxisAlignment: MainAxisAlignment.center,
                  children: [
                    Icon(
                      IconValue,
                      size: 20,
                      color: Enabled ? _Colors.Accent : _Colors.Muted,
                    ),
                    const SizedBox(width: 8),
                    Flexible(
                      child: Text(
                        Label,
                        style: TextStyle(
                          fontWeight: FontWeight.w500,
                          color: _Colors.Ink,
                          fontSize: 14,
                        ),
                      ),
                    ),
                  ],
                )
              : Column(
                  mainAxisSize: MainAxisSize.min,
                  children: [
                    Icon(IconValue, size: 24, color: IconTone),
                    const SizedBox(height: 7),
                    Text(
                      Label,
                      textAlign: TextAlign.center,
                      style: TextStyle(
                        fontSize: 13,
                        height: 1.2,
                        fontWeight: FontWeight.w500,
                        color: Enabled ? _Colors.Ink : _Colors.Muted,
                      ),
                    ),
                    if (!Enabled && DisabledNote != null)
                      Text(
                        DisabledNote,
                        textAlign: TextAlign.center,
                        style: TextStyle(
                          color: _Colors.Muted,
                          fontSize: 11,
                          height: 1.45,
                        ),
                      ),
                  ],
                ),
        ),
      ),
    );
  }

  Widget _ControlTabs(StateSetter SetLocal) => Row(
    children: [
      for (final Tab in _ControlGroup.values)
        Expanded(
          child: Semantics(
            selected: Tab == _Group,
            button: true,
            child: InkWell(
              borderRadius: BorderRadius.circular(12),
              onTap: () {
                if (_Group == Tab) return;
                HapticCue.Detent();
                SetLocal(() => _Group = Tab);
              },
              child: Padding(
                padding: const EdgeInsets.only(top: 10),
                child: Column(
                  mainAxisSize: MainAxisSize.min,
                  children: [
                    Text(
                      Tab.Label,
                      style: TextStyle(
                        fontSize: 14,
                        fontWeight: Tab == _Group
                            ? FontWeight.w700
                            : FontWeight.w500,
                        color: Tab == _Group ? _Colors.Accent : _Colors.Muted,
                      ),
                    ),
                    const SizedBox(height: 9),
                    AnimatedContainer(
                      duration: MediaQuery.disableAnimationsOf(context)
                          ? Duration.zero
                          : const Duration(milliseconds: 160),
                      width: Tab == _Group ? 22 : 0,
                      height: 3,
                      decoration: BoxDecoration(
                        color: _Colors.Accent,
                        borderRadius: BorderRadius.circular(2),
                      ),
                    ),
                  ],
                ),
              ),
            ),
          ),
        ),
    ],
  );

  Widget _BuildSegmentRow<T>({
    required List<(T, String)> Items,
    required T Selected,
    required ValueChanged<T> OnSelect,
    List<IconData>? Glyphs,
    String? Label,
  }) {
    assert(Glyphs == null || Glyphs.length == Items.length);
    final Picker = Container(
      padding: const EdgeInsets.all(3),
      decoration: BoxDecoration(
        color: _Colors.Rail,
        borderRadius: BorderRadius.circular(15),
      ),
      child: Row(
        children: [
          for (final (Index, Item) in Items.indexed)
            Expanded(
              child: Semantics(
                selected: Selected == Item.$1,
                button: true,
                child: InkWell(
                  borderRadius: BorderRadius.circular(12),
                  onTap: () => OnSelect(Item.$1),
                  child: AnimatedContainer(
                    duration: MediaQuery.disableAnimationsOf(context)
                        ? Duration.zero
                        : const Duration(milliseconds: 160),
                    constraints: const BoxConstraints(minHeight: 40),
                    padding: const EdgeInsets.symmetric(vertical: 8),
                    decoration: BoxDecoration(
                      color: Selected == Item.$1
                          ? _Colors.Thumb
                          : Colors.transparent,
                      borderRadius: BorderRadius.circular(12),
                    ),
                    alignment: Alignment.center,
                    child: Row(
                      mainAxisAlignment: MainAxisAlignment.center,
                      children: [
                        if (Glyphs != null &&
                            MediaQuery.textScalerOf(context).scale(14) <=
                                18) ...[
                          Icon(
                            Glyphs[Index],
                            size: 18,
                            color: Selected == Item.$1
                                ? _Colors.Accent
                                : _Colors.Muted,
                          ),
                          const SizedBox(width: 6),
                        ],
                        Flexible(
                          child: Text(
                            Item.$2,
                            textAlign: TextAlign.center,
                            style: TextStyle(
                              color: Selected == Item.$1
                                  ? _Colors.Accent
                                  : _Colors.Muted,
                              fontSize: 13.5,
                              fontWeight: Selected == Item.$1
                                  ? FontWeight.w600
                                  : FontWeight.w500,
                            ),
                          ),
                        ),
                      ],
                    ),
                  ),
                ),
              ),
            ),
        ],
      ),
    );
    if (Label == null) return Picker;
    return LayoutBuilder(
      builder: (Context, Bounds) {
        final Title = Text(
          Label,
          style: TextStyle(
            color: _Colors.Muted,
            fontSize: 13.5,
            fontWeight: FontWeight.w500,
          ),
        );
        final Font = MediaQuery.textScalerOf(Context).scale(13.5);
        if (Font > 16 || Bounds.maxWidth < 78 + Items.length * Font * 5) {
          return Column(
            crossAxisAlignment: CrossAxisAlignment.stretch,
            children: [Title, const SizedBox(height: 6), Picker],
          );
        }
        return Row(
          children: [
            SizedBox(width: 78, child: Title),
            Expanded(child: Picker),
          ],
        );
      },
    );
  }

  Widget _BuildControlPanelBody(
    BuildContext PanelCtx, {
    required bool IsDrawer,
  }) {
    return StatefulBuilder(
      builder: (PanelCtx, SetLocal) => Column(
        mainAxisSize: MainAxisSize.min,
        crossAxisAlignment: CrossAxisAlignment.stretch,
        children: [
          // 顶部标题与断开操作
          Padding(
            padding: EdgeInsets.fromLTRB(20, IsDrawer ? 12 : 8, 8, 2),
            child: Row(
              children: [
                Expanded(
                  child: Text(
                    widget.Peer.Name,
                    maxLines: 1,
                    overflow: TextOverflow.ellipsis,
                    style: TextStyle(
                      color: _Colors.Ink,
                      fontSize: 18,
                      fontWeight: FontWeight.w700,
                    ),
                  ),
                ),
                IconButton(
                  tooltip: _Landscape ? '切竖屏' : '切横屏',
                  icon: Icon(
                    Icons.screen_rotation_rounded,
                    color: _Colors.Ink,
                    size: 20,
                  ),
                  onPressed: () {
                    Navigator.pop(PanelCtx);
                    _ToggleOrientation();
                  },
                ),
                TextButton(
                  style: TextButton.styleFrom(
                    backgroundColor: _Colors.DangerSurface,
                    foregroundColor: _Colors.Danger,
                    padding: const EdgeInsets.symmetric(
                      horizontal: 13,
                      vertical: 7,
                    ),
                    minimumSize: Size.zero,
                    shape: RoundedRectangleBorder(
                      borderRadius: BorderRadius.circular(999),
                    ),
                  ),
                  onPressed: () {
                    Navigator.pop(PanelCtx);
                    _ExitPage();
                  },
                  child: const Text(
                    '断开',
                    style: TextStyle(
                      fontSize: 12.5,
                      fontWeight: FontWeight.w600,
                    ),
                  ),
                ),
                IconButton(
                  tooltip: '关闭面板',
                  onPressed: () => Navigator.pop(PanelCtx),
                  icon: Icon(
                    Icons.close_rounded,
                    color: _Colors.Muted,
                    size: 20,
                  ),
                ),
              ],
            ),
          ),
          Padding(
            padding: const EdgeInsets.symmetric(horizontal: 10),
            child: _ControlTabs(SetLocal),
          ),
          Divider(color: _Colors.Line, height: 1),
          Flexible(
            child: ListView(
              shrinkWrap: true,
              primary: false,
              key: ValueKey(_Group),
              padding: const EdgeInsets.fromLTRB(16, 14, 16, 16),
              children: [
                if (_Group == _ControlGroup.Input) ...[
                  if (!_Viewing) ...[
                    _BuildSegmentRow<bool>(
                      Items: const [(false, '直接触控'), (true, '鼠标指针')],
                      Glyphs: const [
                        Icons.touch_app_outlined,
                        Icons.mouse_outlined,
                      ],
                      Selected: _Trackpad,
                      OnSelect: (V) {
                        if (!_CanInput) return;
                        _ChoosePointer(V);
                        Navigator.pop(PanelCtx);
                      },
                    ),
                    const SizedBox(height: 12),
                  ],
                  _BuildQuickActionsRow(PanelCtx, SetLocal),
                  const SizedBox(height: 12),
                ],
                if (_Group == _ControlGroup.Picture) ...[
                  _PerformanceControls(SetLocal),
                  const SizedBox(height: 12),
                  if (_UsingNative && _HostDisplays.length > 1)
                    ..._BuildMultiDisplaySection(SetLocal),
                  Material(
                    color: _Colors.Surface,
                    clipBehavior: Clip.antiAlias,
                    borderRadius: BorderRadius.circular(17),
                    child: Column(
                      children: [
                        _BuildVirtualDisplayCard(PanelCtx, SetLocal),
                        Divider(
                          color: _Colors.Line,
                          height: 1,
                          indent: 47,
                          endIndent: 14,
                        ),
                        _BuildResolutionListSection(
                          PanelCtx,
                          _BuildResolutionList(),
                        ),
                      ],
                    ),
                  ),
                  const SizedBox(height: 16),
                  ..._BuildQualityControlsSection(PanelCtx, SetLocal),
                  if (_HostHdrSupported) ...[
                    _BuildQuickActionButton(
                      IconValue: Icons.hdr_on_rounded,
                      Label: _ActiveHdr10 ? 'HDR10' : 'HDR',
                      Active: _PreferHdr10,
                      OnTap: () {
                        HapticCue.Detent();
                        Navigator.pop(PanelCtx);
                        _SetState(() {
                          _PreferHdr10 = !_PreferHdr10;
                          if (_PreferHdr10) _PreferHevc = true;
                        });
                        _ReconnectAfterPause(
                          _PreferHdr10
                              ? '正在开启 H.265 10-bit HDR…'
                              : '正在切换回 SDR 色彩…',
                        );
                      },
                    ),
                  ],
                ],
                if (_Group == _ControlGroup.Tools) ...[
                  if (_Viewing)
                    Padding(
                      padding: const EdgeInsets.only(bottom: 10),
                      child: Text(
                        '仅观看时，部分工具暂停使用',
                        style: TextStyle(color: _Colors.Muted, fontSize: 12),
                      ),
                    ),
                  _BuildQuickActionsRow(PanelCtx, SetLocal),
                  const SizedBox(height: 12),
                ],
                ..._BuildSessionSwitchesSection(PanelCtx, SetLocal),
              ],
            ),
          ),
        ],
      ),
    );
  }

  Widget _BuildQuickActionsRow(BuildContext PanelCtx, StateSetter SetLocal) =>
      LayoutBuilder(
        builder: (Context, Bounds) {
          final Columns = _Group == _ControlGroup.Input
              ? (_Viewing ? 1 : 3)
              : Bounds.maxWidth >= 280 &&
                    MediaQuery.textScalerOf(Context).scale(13) <= 18
              ? 3
              : 2;
          final Width = (Bounds.maxWidth - (Columns - 1) * 8) / Columns;
          void Run(VoidCallback Action) {
            Navigator.pop(PanelCtx);
            Action();
          }

          final Actions = <Widget>[
            if (_Group == _ControlGroup.Input) ...[
              if (_Viewing)
                _BuildQuickActionButton(
                  IconValue: Icons.edit_outlined,
                  Label: '本地批注',
                  OnTap: () => Run(_StartAnnotation),
                ),
              if (!_Viewing) ...[
                _BuildQuickActionButton(
                  IconValue: Icons.keyboard_outlined,
                  Label: '键盘',
                  OnTap: _CanInput ? () => Navigator.pop(PanelCtx, true) : null,
                ),
                _BuildQuickActionButton(
                  IconValue: Icons.desktop_windows_outlined,
                  Label: '桌面',
                  OnTap: _CanInput
                      ? () =>
                            Run(() => unawaited(_SendCombo(const [0x5B, 0x20])))
                      : null,
                ),
                _BuildQuickActionButton(
                  IconValue: Icons.view_carousel_outlined,
                  Label: '窗口',
                  OnTap: _CanInput
                      ? () =>
                            Run(() => unawaited(_SendCombo(const [0x5B, 0x0F])))
                      : null,
                ),
              ],
            ] else ...[
              if (Platform.isAndroid)
                _BuildQuickActionButton(
                  IconValue: Icons.picture_in_picture_alt_rounded,
                  Label: '小窗',
                  OnTap: () => Run(_EnterMiniWindow),
                ),
              _BuildQuickActionButton(
                IconValue: Icons.folder_outlined,
                Label: '文件',
                DisabledNote: _Viewing ? null : '未授权',
                OnTap: _CanInput && ((widget.Capabilities ?? 1) & 1) != 0
                    ? () => Run(() => unawaited(_OpenSessionTool(Files: true)))
                    : null,
              ),
              _BuildQuickActionButton(
                IconValue: Icons.terminal_rounded,
                Label: '终端',
                DisabledNote: _Viewing ? null : '未授权',
                OnTap: _CanInput && ((widget.Capabilities ?? 2) & 2) != 0
                    ? () => Run(() => unawaited(_OpenSessionTool(Files: false)))
                    : null,
              ),

              _BuildQuickActionButton(
                IconValue: Icons.add_to_queue_rounded,
                Label: _ExtendSecondScreen ? '副屏中' : '无线副屏',
                Active: _ExtendSecondScreen,
                OnTap: !_CanInput
                    ? null
                    : () {
                        HapticCue.Detent();
                        Navigator.pop(PanelCtx);
                        _SetState(() {
                          _ExtendSecondScreen = !_ExtendSecondScreen;
                          if (_ExtendSecondScreen) {
                            _VirtualDisplayMode = true;
                            _MatchPhoneResolution = true;
                          }
                        });
                        _ReconnectAfterPause(
                          _ExtendSecondScreen ? '正在开启无线扩展副屏…' : '正在切回标准远控桌面…',
                        );
                      },
              ),
              _BuildQuickActionButton(
                IconValue: Icons.screen_rotation_alt_rounded,
                Label: '体感瞄准',
                DisabledNote: _Viewing || _UsingNative ? null : '需直连',
                Active: _GyroAim,
                OnTap: !_CanInput || !_UsingNative
                    ? null
                    : () {
                        HapticCue.Detent();
                        final Next = !_GyroAim;
                        _SetState(() => _GyroAim = Next);
                        SetLocal(() {});
                        NativeDesktopBridge.SetGyroAim(
                          Next,
                          Sensitivity: _Game?.Sensitivity ?? 1.2,
                        );
                      },
              ),
              _BuildQuickActionButton(
                IconValue: Icons.camera_alt_outlined,
                Label: '截屏',
                OnTap: !_VideoLive
                    ? null
                    : () async {
                        HapticCue.Detent();
                        Navigator.pop(PanelCtx);
                        await Future<void>.delayed(
                          const Duration(milliseconds: 180),
                        );
                        final FileName =
                            await DisplayModeBridge.CaptureScreenshot();
                        if (!mounted) return;
                        ScaffoldMessenger.of(context).showSnackBar(
                          SnackBar(
                            content: Text(
                              FileName != null
                                  ? '已保存截屏至 相册/LanRemote/$FileName'
                                  : '截屏失败，请稍后重试',
                            ),
                            duration: const Duration(seconds: 2),
                          ),
                        );
                      },
              ),
            ],
          ];
          return Wrap(
            spacing: 8,
            runSpacing: 10,
            children: [
              for (final Action in Actions)
                SizedBox(width: Width, child: Action),
            ],
          );
        },
      );

  List<Widget> _BuildMultiDisplaySection(StateSetter SetLocal) => [
    const SizedBox(height: 14),
    Text(
      '多显示器切换',
      style: TextStyle(
        color: _Colors.Muted,
        fontSize: 12,
        fontWeight: FontWeight.w600,
      ),
    ),
    const SizedBox(height: 8),
    Wrap(
      spacing: 8,
      runSpacing: 8,
      children: [
        for (int Index = 0; Index < _HostDisplays.length; Index++)
          Builder(
            builder: (_) {
              final D = _HostDisplays[Index];
              final Id = (D['id'] as num?)?.toInt() ?? 0;
              final W = (D['width'] as num?)?.toInt() ?? 0;
              final H = (D['height'] as num?)?.toInt() ?? 0;
              final IsPrimary = D['primary'] == true;
              final IsVirtual = D['virtual'] == true;
              final Selected = Id == _ActiveDisplayId;
              final Tag = IsVirtual
                  ? '虚拟屏 $Id'
                  : IsPrimary
                  ? '主屏'
                  : '副屏 ${Index + 1}';
              return ChoiceChip(
                label: Text('$Tag · ${W}×$H'),
                selected: Selected,
                selectedColor: _Colors.Accent.withValues(alpha: 0.28),
                backgroundColor: _Colors.Surface,
                side: BorderSide(
                  color: Selected ? _Colors.Accent : _Colors.Line,
                ),
                labelStyle: TextStyle(
                  color: _Colors.Ink,
                  fontSize: 12,
                  fontWeight: Selected ? FontWeight.w600 : FontWeight.w500,
                ),
                onSelected: Selected || Id <= 0
                    ? null
                    : (_) {
                        HapticCue.Detent();
                        _SetState(() => _ActiveDisplayId = Id);
                        SetLocal(() {});
                        _Active?.RequestSelectDisplay(Id);
                      },
              );
            },
          ),
      ],
    ),
  ];

  Widget _BuildVirtualDisplayCard(
    BuildContext PanelCtx,
    StateSetter SetLocal,
  ) => SessionSwitchRow(
    Title: '虚拟显示器',
    Glyph: Icons.desktop_windows_outlined,
    Note: _VirtualDisplayMode && !_HostVirtualDisplayReady
        ? '未就绪，使用实体屏幕'
        : null,
    Value: _VirtualDisplayMode,
    OnChanged: (V) {
      HapticCue.Toggle(V);
      final Phone = _PhoneMatchedResolution();
      SetLocal(() {
        _VirtualDisplayMode = V;
        if (V) {
          _MatchPhoneResolution = true;
          _SelectedWidth = Phone.$1;
          _SelectedHeight = Phone.$2;
        }
      });
      _SetState(() {
        _VirtualDisplayMode = V;
        if (V) {
          _MatchPhoneResolution = true;
          _SelectedWidth = Phone.$1;
          _SelectedHeight = Phone.$2;
        }
      });
      unawaited(_SaveDesktopPrefs());
      Navigator.pop(PanelCtx);
      _ReconnectAfterPause(
        V ? '正在独占创建 ${Phone.$1} × ${Phone.$2} 虚拟屏（息屏主控接管）…' : '正在恢复电脑实体显示器…',
      );
    },
  );

  Widget _SettingTitle(String Label, String Value) => Wrap(
    alignment: WrapAlignment.spaceBetween,
    crossAxisAlignment: WrapCrossAlignment.center,
    spacing: 8,
    runSpacing: 2,
    children: [
      Text(
        Label,
        style: TextStyle(
          color: _Colors.Ink,
          fontWeight: FontWeight.w500,
          fontSize: 14.5,
        ),
      ),
      Text(
        Value,
        style: TextStyle(
          color: _Colors.Muted,
          fontSize: 13,
          fontFeatures: [FontFeature.tabularFigures()],
        ),
      ),
    ],
  );

  Widget _BuildResolutionListSection(
    BuildContext PanelCtx,
    List<_ResolutionPreset> Presets,
  ) => ExpansionTile(
    tilePadding: const EdgeInsets.symmetric(horizontal: 14),
    minTileHeight: 52,
    leading: Icon(Icons.aspect_ratio_rounded, color: _Colors.Muted, size: 21),
    title: _SettingTitle('分辨率', '$_SelectedWidth × $_SelectedHeight'),
    children: [
      for (var Index = 0; Index < Presets.length; ++Index) ...[
        if (Index > 0)
          Divider(color: _Colors.Line, height: 1, indent: 14, endIndent: 14),
        _BuildResolutionRow(
          Preset: Presets[Index],
          Selected:
              _SelectedWidth == Presets[Index].Width &&
              _SelectedHeight == Presets[Index].Height,
          OnTap: () {
            Navigator.pop(PanelCtx);
            _SelectResolution(Presets[Index]);
          },
        ),
      ],
    ],
  );
}
