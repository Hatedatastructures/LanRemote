part of 'desktop_page.dart';

extension _DesktopDisplaySheet on _MobileDesktopPageState {
  /// 横屏采用右侧毛玻璃滑出抽屉，竖屏自适应底部圆角面板，内置清晰 W × H 分辨率列表与独立虚拟屏切换。
  Future<void> _ShowControlPanel() async {
    HapticCue.Tap();
    _HudIdleTimer?.cancel();
    final Size = MediaQuery.sizeOf(context);
    final IsWide = Size.width > Size.height;
    if (IsWide) {
      await showGeneralDialog<void>(
        context: context,
        barrierDismissible: true,
        barrierLabel: '关闭控制面板',
        barrierColor: Colors.black45,
        transitionDuration: const Duration(milliseconds: 220),
        pageBuilder: (DialogCtx, _, _) => Align(
          alignment: Alignment.centerRight,
          child: SizedBox(
            width: (Size.width * 0.44).clamp(320.0, 384.0),
            height: Size.height,
            child: Material(
              color: _DrawerBg,
              shape: const RoundedRectangleBorder(
                borderRadius: BorderRadius.horizontal(
                  left: Radius.circular(20),
                ),
                side: BorderSide(color: _Hairline),
              ),
              clipBehavior: Clip.antiAlias,
              child: _BuildControlPanelBody(DialogCtx, IsDrawer: true),
            ),
          ),
        ),
        transitionBuilder: (_, Anim, _, Child) => SlideTransition(
          position: Anim.drive(
            Tween<Offset>(
              begin: const Offset(1, 0),
              end: Offset.zero,
            ).chain(CurveTween(curve: Curves.easeOutCubic)),
          ),
          child: Child,
        ),
      );
    } else {
      await showModalBottomSheet<void>(
        context: context,
        backgroundColor: _DrawerBg,
        showDragHandle: true,
        isScrollControlled: true,
        shape: const RoundedRectangleBorder(
          borderRadius: BorderRadius.vertical(top: Radius.circular(22)),
        ),
        builder: (SheetCtx) => FractionallySizedBox(
          heightFactor: 0.84,
          child: _BuildControlPanelBody(SheetCtx, IsDrawer: false),
        ),
      );
    }
    if (mounted) _TouchHud();
  }

  Widget _BuildQuickActionButton({
    required IconData IconValue,
    required String Label,
    required VoidCallback? OnTap,
    bool Active = false,
  }) => Expanded(
    child: InkWell(
      onTap: OnTap,
      borderRadius: BorderRadius.circular(12),
      child: Container(
        padding: const EdgeInsets.symmetric(vertical: 10),
        decoration: BoxDecoration(
          color: Active ? _UuBlue.withValues(alpha: 0.22) : _GroupBg,
          borderRadius: BorderRadius.circular(12),
          border: Border.all(
            color: Active ? _UuBlue.withValues(alpha: 0.65) : _Hairline,
          ),
        ),
        child: Column(
          mainAxisSize: MainAxisSize.min,
          children: [
            Icon(
              IconValue,
              size: 19,
              color: OnTap == null
                  ? const Color(0xFF475569)
                  : Active
                  ? const Color(0xFF60A5FA)
                  : Colors.white,
            ),
            const SizedBox(height: 4),
            Text(
              Label,
              maxLines: 1,
              overflow: TextOverflow.ellipsis,
              style: TextStyle(
                color: OnTap == null ? const Color(0xFF475569) : Colors.white70,
                fontSize: 11,
                fontWeight: FontWeight.w500,
              ),
            ),
          ],
        ),
      ),
    ),
  );

  Widget _BuildSegmentRow<T>({
    required List<(T, String)> Items,
    required T Selected,
    required ValueChanged<T> OnSelect,
  }) => Container(
    padding: const EdgeInsets.all(3),
    decoration: BoxDecoration(
      color: _GroupBg,
      borderRadius: BorderRadius.circular(11),
      border: Border.all(color: _Hairline),
    ),
    child: Row(
      children: [
        for (final Item in Items)
          Expanded(
            child: GestureDetector(
              behavior: HitTestBehavior.opaque,
              onTap: () => OnSelect(Item.$1),
              child: AnimatedContainer(
                duration: const Duration(milliseconds: 160),
                padding: const EdgeInsets.symmetric(vertical: 8),
                decoration: BoxDecoration(
                  color: Selected == Item.$1 ? _UuBlue : Colors.transparent,
                  borderRadius: BorderRadius.circular(8),
                ),
                alignment: Alignment.center,
                child: Text(
                  Item.$2,
                  style: TextStyle(
                    color: Selected == Item.$1 ? Colors.white : Colors.white70,
                    fontSize: 12.5,
                    fontWeight: Selected == Item.$1
                        ? FontWeight.w600
                        : FontWeight.w500,
                  ),
                ),
              ),
            ),
          ),
      ],
    ),
  );

  Widget _BuildControlPanelBody(
    BuildContext PanelCtx, {
    required bool IsDrawer,
  }) {
    final Presets = _BuildResolutionList();
    return StatefulBuilder(
      builder: (PanelCtx, SetLocal) => SafeArea(
        left: false,
        top: IsDrawer,
        bottom: true,
        child: Column(
          crossAxisAlignment: CrossAxisAlignment.stretch,
          children: [
            // 顶部标题与断开操作
            Padding(
              padding: EdgeInsets.fromLTRB(18, IsDrawer ? 14 : 4, 14, 12),
              child: Row(
                children: [
                  Expanded(
                    child: Column(
                      crossAxisAlignment: CrossAxisAlignment.start,
                      children: [
                        Text(
                          widget.Peer.Name,
                          maxLines: 1,
                          overflow: TextOverflow.ellipsis,
                          style: const TextStyle(
                            color: Colors.white,
                            fontSize: 16.5,
                            fontWeight: FontWeight.w700,
                          ),
                        ),
                        const SizedBox(height: 2),
                        ValueListenableBuilder<_DesktopTelemetry>(
                          valueListenable: _Telemetry,
                          builder: (_, Info, _) => Text(
                            Info.Stats.isNotEmpty ? Info.Stats : _Status,
                            maxLines: 1,
                            overflow: TextOverflow.ellipsis,
                            style: const TextStyle(
                              color: _Muted,
                              fontSize: 11.5,
                              fontFeatures: [FontFeature.tabularFigures()],
                            ),
                          ),
                        ),
                      ],
                    ),
                  ),
                  const SizedBox(width: 8),
                  TextButton(
                    style: TextButton.styleFrom(
                      backgroundColor: const Color(0x33EF4444),
                      foregroundColor: const Color(0xFFFCA5A5),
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
                ],
              ),
            ),
            const Divider(color: _Hairline, height: 1),
            Expanded(
              child: ListView(
                padding: const EdgeInsets.fromLTRB(16, 14, 16, 20),
                children: [
                  // 快捷操作行
                  _BuildQuickActionsRow(PanelCtx, SetLocal),
                  if (_UsingNative && _HostDisplays.length > 1)
                    ..._BuildMultiDisplaySection(SetLocal),
                  const SizedBox(height: 16),
                  // 独立虚拟屏幕开关卡片
                  _BuildVirtualDisplayCard(PanelCtx, SetLocal),
                  const SizedBox(height: 16),
                  // 清晰 W × H 分辨率列表
                  _BuildResolutionListSection(PanelCtx, Presets),
                  const SizedBox(height: 16),
                  // 帧率、码率、编码、系统缩放、画面填充
                  ..._BuildQualityControlsSection(PanelCtx, SetLocal),
                  const SizedBox(height: 16),
                  // 会话开关、游戏键位与能耗状态
                  ..._BuildSessionSwitchesSection(PanelCtx, SetLocal),
                ],
              ),
            ),
          ],
        ),
      ),
    );
  }

  Widget _BuildQuickActionsRow(BuildContext PanelCtx, StateSetter SetLocal) =>
      Row(
        children: [
          if (!widget.ViewOnly) ...[
            _BuildQuickActionButton(
              IconValue: _Trackpad
                  ? Icons.mouse_outlined
                  : Icons.touch_app_outlined,
              Label: _Trackpad ? '指针' : '触控',
              Active: !_Trackpad,
              OnTap: !_Ready
                  ? null
                  : () {
                      HapticCue.Detent();
                      _ReleaseNativeInput();
                      _SetState(() => _Trackpad = !_Trackpad);
                      SetLocal(() {});
                      unawaited(_SaveViewport());
                      if (!_UsingNative && _WebMounted) {
                        unawaited(
                          _Web.runJavaScript('PointerMode($_Trackpad)'),
                        );
                      }
                    },
            ),
            const SizedBox(width: 8),
            _BuildQuickActionButton(
              IconValue: Icons.keyboard_outlined,
              Label: '键盘',
              Active: _InlineIme,
              OnTap: !_Ready
                  ? null
                  : () {
                      Navigator.pop(PanelCtx);
                      _SetState(() => _InlineIme = !_InlineIme);
                    },
            ),
            const SizedBox(width: 8),
          ],
          _BuildQuickActionButton(
            IconValue: Icons.screen_rotation_rounded,
            Label: _Landscape ? '切竖屏' : '切横屏',
            Active: _Landscape,
            OnTap: () {
              Navigator.pop(PanelCtx);
              unawaited(_ToggleOrientation());
            },
          ),
          const SizedBox(width: 8),
          _BuildQuickActionButton(
            IconValue: Icons.add_to_queue_rounded,
            Label: _ExtendSecondScreen ? '副屏中' : '无线副屏',
            Active: _ExtendSecondScreen,
            OnTap: () {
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
          if (_HostHdrSupported) ...[
            const SizedBox(width: 8),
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
                  _PreferHdr10 ? '正在开启 H.265 10-bit HDR…' : '正在切换回 SDR 色彩…',
                );
              },
            ),
          ],
          const SizedBox(width: 8),
          _BuildQuickActionButton(
            IconValue: Icons.screen_rotation_alt_rounded,
            Label: '体感瞄准',
            Active: _GyroAim,
            OnTap: !_Ready || !_UsingNative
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
          const SizedBox(width: 8),
          _BuildQuickActionButton(
            IconValue: Icons.camera_alt_outlined,
            Label: '截屏',
            OnTap: !_Ready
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
          const SizedBox(width: 8),
          _BuildQuickActionButton(
            IconValue: Icons.terminal_rounded,
            Label: '纯终端',
            OnTap: () {
              Navigator.pop(PanelCtx);
              _SwitchToPureTerminal();
            },
          ),
        ],
      );

  List<Widget> _BuildMultiDisplaySection(StateSetter SetLocal) => [
    const SizedBox(height: 14),
    const Text(
      '多显示器切换',
      style: TextStyle(
        color: Color(0xFFB8C4D8),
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
                selectedColor: _UuBlue.withValues(alpha: 0.28),
                backgroundColor: _GroupBg,
                side: BorderSide(color: Selected ? _UuBlue : _Hairline),
                labelStyle: TextStyle(
                  color: Selected ? Colors.white : const Color(0xFFD6DEEE),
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

  Widget _BuildVirtualDisplayCard(BuildContext PanelCtx, StateSetter SetLocal) =>
      Container(
        padding: const EdgeInsets.fromLTRB(14, 10, 10, 10),
        decoration: BoxDecoration(
          color: _GroupBg,
          borderRadius: BorderRadius.circular(14),
          border: Border.all(
            color: _VirtualDisplayMode
                ? _UuBlue.withValues(alpha: 0.6)
                : _Hairline,
          ),
        ),
        child: Row(
          children: [
            Expanded(
              child: Column(
                crossAxisAlignment: CrossAxisAlignment.start,
                children: [
                  Row(
                    children: [
                      const Text(
                        '虚拟屏匹配分辨率',
                        style: TextStyle(
                          color: Colors.white,
                          fontSize: 14,
                          fontWeight: FontWeight.w600,
                        ),
                      ),
                      const SizedBox(width: 6),
                      Container(
                        padding: const EdgeInsets.symmetric(
                          horizontal: 6,
                          vertical: 2,
                        ),
                        decoration: BoxDecoration(
                          color: _HostVirtualDisplayReady
                              ? _Green.withValues(alpha: 0.16)
                              : const Color(0x22FFFFFF),
                          borderRadius: BorderRadius.circular(5),
                        ),
                        child: Text(
                          _HostVirtualDisplayReady ? '已就绪' : '回退主屏',
                          style: TextStyle(
                            color: _HostVirtualDisplayReady ? _Green : _Muted,
                            fontSize: 10.5,
                            fontWeight: FontWeight.w600,
                          ),
                        ),
                      ),
                    ],
                  ),
                  const SizedBox(height: 3),
                  Text(
                    _HostVirtualDisplayReady
                        ? '接管主屏保留所有窗口与图标，按下方 宽 × 高 无黑边显示，断开自动恢复'
                        : '电脑未安装 SudoVDA 驱动，开启时将回退实体屏',
                    style: const TextStyle(color: _Muted, fontSize: 11.5),
                  ),
                ],
              ),
            ),
            Switch.adaptive(
              value: _VirtualDisplayMode,
              activeTrackColor: _UuBlue,
              onChanged: (V) {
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
                  V
                      ? '正在独占创建 ${Phone.$1} × ${Phone.$2} 虚拟屏（息屏主控接管）…'
                      : '正在恢复电脑实体显示器…',
                );
              },
            ),
          ],
        ),
      );

  Widget _BuildResolutionListSection(
    BuildContext PanelCtx,
    List<_ResolutionPreset> Presets,
  ) => Column(
    crossAxisAlignment: CrossAxisAlignment.stretch,
    children: [
      Row(
        mainAxisAlignment: MainAxisAlignment.spaceBetween,
        children: [
          const Text(
            '分辨率',
            style: TextStyle(
              color: _Muted,
              fontSize: 12,
              fontWeight: FontWeight.w600,
            ),
          ),
          Text(
            _VirtualDisplayMode ? '虚拟屏输出规格' : '串流渲染规格',
            style: const TextStyle(color: _Muted, fontSize: 11.5),
          ),
        ],
      ),
      const SizedBox(height: 8),
      Container(
        decoration: BoxDecoration(
          color: _GroupBg,
          borderRadius: BorderRadius.circular(14),
          border: Border.all(color: _Hairline),
        ),
        clipBehavior: Clip.antiAlias,
        child: Column(
          children: [
            for (var Index = 0; Index < Presets.length; ++Index) ...[
              if (Index > 0)
                const Divider(
                  color: _Hairline,
                  height: 1,
                  indent: 14,
                  endIndent: 14,
                ),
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
        ),
      ),
    ],
  );
}
