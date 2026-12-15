part of 'desktop_page.dart';

extension _DesktopQualitySheets on _MobileDesktopPageState {
  List<Widget> _BuildQualityControlsSection(
    BuildContext PanelCtx,
    StateSetter SetLocal,
  ) => [
    // 帧率挡位：30 / 60 / 144（屏幕不支持 144Hz 时自动显示屏幕最高刷新率）
    _BuildSegmentRow<int>(
      Label: '帧率',
      Items: [for (final Rate in _BuildFpsTiers()) (Rate, '$Rate Hz')],
      Selected: _ResolvedTargetFps(),
      OnSelect: (Rate) {
        if (_ResolvedTargetFps() == Rate) return;
        HapticCue.Detent();
        final NextTarget = Rate > 60 ? 144 : Rate;
        SetLocal(() => _TargetFps = NextTarget);
        _SetState(() => _TargetFps = NextTarget);
        unawaited(_SaveDesktopPrefs());
        Navigator.pop(PanelCtx);
        _ReconnectAfterPause('正在切换至 $Rate Hz…');
      },
    ),
    const SizedBox(height: 10),

    Material(
      color: _Colors.Surface,
      borderRadius: BorderRadius.circular(17),
      clipBehavior: Clip.antiAlias,
      child: ExpansionTile(
        minTileHeight: 52,
        leading: Icon(Icons.equalizer_rounded, color: _Colors.Muted, size: 21),
        tilePadding: const EdgeInsets.symmetric(horizontal: 14),
        childrenPadding: const EdgeInsets.symmetric(horizontal: 12),
        title: _SettingTitle(
          '码率',
          _BitrateKbps == 0 ? '自动' : '${(_BitrateKbps / 1000).round()} Mbps',
        ),
        children: [
          const SizedBox(height: 8),
          Wrap(
            spacing: 7,
            runSpacing: 7,
            children: [
              for (final Preset in const [
                (0, '自动'),
                (16000, '16M'),
                (30000, '30M'),
                (60000, '60M'),
                (120000, '120M'),
                (180000, '180M'),
                (500000, '500M'),
              ])
                GestureDetector(
                  onTap: () {
                    if (_BitrateKbps == Preset.$1) return;
                    HapticCue.Detent();
                    SetLocal(() => _BitrateKbps = Preset.$1);
                    _SetState(() => _BitrateKbps = Preset.$1);
                    unawaited(_SaveDesktopPrefs());
                    if (_UsingNative && _Ready) {
                      if (Preset.$1 > 0) {
                        NativeDesktopBridge.SetBitrate(Preset.$1);
                      } else {
                        final AutoKbps =
                            _SelectedWidth * _SelectedHeight >= 3840 * 2160
                            ? 60000
                            : _SelectedWidth * _SelectedHeight >= 2560 * 1440
                            ? 42000
                            : 24000;
                        NativeDesktopBridge.SetBitrate(AutoKbps);
                      }
                    } else if (_Ready) {
                      Navigator.pop(PanelCtx);
                      _ReconnectAfterPause('正在应用新码率…');
                    }
                  },
                  child: AnimatedContainer(
                    duration: const Duration(milliseconds: 150),
                    padding: const EdgeInsets.symmetric(
                      horizontal: 11.5,
                      vertical: 6.5,
                    ),
                    decoration: BoxDecoration(
                      color: _BitrateKbps == Preset.$1
                          ? _Colors.Selected
                          : _Colors.Surface,
                      borderRadius: BorderRadius.circular(10),
                      border: Border.all(
                        color: _BitrateKbps == Preset.$1
                            ? _Colors.Accent
                            : _Colors.Line,
                      ),
                    ),
                    child: Text(
                      Preset.$2,
                      style: TextStyle(
                        color: _BitrateKbps == Preset.$1
                            ? _Colors.Accent
                            : _Colors.Muted,
                        fontSize: 12,
                        fontWeight: _BitrateKbps == Preset.$1
                            ? FontWeight.w600
                            : FontWeight.w500,
                        fontFeatures: const [FontFeature.tabularFigures()],
                      ),
                    ),
                  ),
                ),
            ],
          ),
          const SizedBox(height: 6),
          SliderTheme(
            data: SliderTheme.of(PanelCtx).copyWith(
              activeTrackColor: _Colors.Accent,
              inactiveTrackColor: _Colors.Line,
              thumbColor: _Colors.Accent,
              overlayColor: _Colors.Accent.withValues(alpha: 0.2),
              trackHeight: 3,
            ),
            child: Slider(
              min: 4,
              max: 500,
              divisions: 496,
              value: (_BitrateKbps == 0 ? 30.0 : _BitrateKbps / 1000.0).clamp(
                4.0,
                500.0,
              ),
              onChanged: (Mbps) {
                final NextKbps = (Mbps.round() * 1000).clamp(4000, 500000);
                SetLocal(() => _BitrateKbps = NextKbps);
              },
              onChangeEnd: (Mbps) {
                final NextKbps = (Mbps.round() * 1000).clamp(4000, 500000);
                HapticCue.Detent();
                _SetState(() => _BitrateKbps = NextKbps);
                unawaited(_SaveDesktopPrefs());
                if (_UsingNative && _Ready) {
                  NativeDesktopBridge.SetBitrate(NextKbps);
                }
              },
            ),
          ),
        ],
      ),
    ),
    const SizedBox(height: 10),
    _BuildSegmentRow<bool>(
      Label: '帧率模式',
      Items: const [(false, '按需刷新'), (true, '恒定帧率')],
      Selected: _PerfFullFps,
      OnSelect: (FullFps) {
        if (_PerfFullFps == FullFps) return;
        HapticCue.Toggle(FullFps);
        SetLocal(() => _PerfFullFps = FullFps);
        _SetState(() => _PerfFullFps = FullFps);
        unawaited(_SaveDesktopPrefs());
        if (_UsingNative && _Ready) {
          NativeDesktopBridge.SetStreamPerformance(
            FullFps: FullFps,
            FullBitrate: false,
          );
        }
      },
    ),
    const SizedBox(height: 10),

    // 画面填充模式
    _BuildSegmentRow<String>(
      Label: '画面填充',
      Items: const [('fit', '适应'), ('cover', '铺满'), ('pixel', '原始 1:1')],
      Selected: _DocumentMode,
      OnSelect: (Mode) async {
        HapticCue.Detent();
        SetLocal(() {
          _DocumentMode = Mode;
          _Zoom = 1;
        });
        _SetState(() {});
        await _ApplyViewport();
        await _SaveViewport();
      },
    ),
    const SizedBox(height: 10),
    // 编码切换需要重新协商会话。
    _BuildSegmentRow<bool>(
      Label: '编码格式',
      Items: const [(true, 'H.265'), (false, 'H.264')],
      Selected: _PreferHevc,
      OnSelect: (Hevc) {
        if (_PreferHevc == Hevc) return;
        HapticCue.Detent();
        SetLocal(() => _PreferHevc = Hevc);
        _SetState(() => _PreferHevc = Hevc);
        unawaited(_SaveDesktopPrefs());
        Navigator.pop(PanelCtx);
        _ReconnectAfterPause(Hevc ? '正在切换 H.265 硬件编码…' : '正在切换 H.264 编码…');
      },
    ),
    const SizedBox(height: 10),

    // 被控端 Windows 系统 DPI 缩放（实时生效，无需断线重连，断开后自动还原）
    ValueListenableBuilder<({int Current, int Recommended, List<int> Values})>(
      valueListenable: _HostScale,
      builder: (_, ScaleState, _) {
        final Options = ScaleState.Values.isNotEmpty
            ? ScaleState.Values
            : const [100, 125, 150, 175, 200];
        return Column(
          crossAxisAlignment: CrossAxisAlignment.stretch,
          children: [
            Wrap(
              alignment: WrapAlignment.spaceBetween,
              children: [
                Text(
                  '系统缩放',
                  style: TextStyle(
                    color: _Colors.Muted,
                    fontSize: 12,
                    fontWeight: FontWeight.w600,
                  ),
                ),
                Text(
                  ScaleState.Current > 0
                      ? '${ScaleState.Current}% · 断开后恢复'
                      : '断开后恢复',
                  style: TextStyle(
                    color: _Colors.Muted,
                    fontSize: 11,
                    fontFeatures: [FontFeature.tabularFigures()],
                  ),
                ),
              ],
            ),
            const SizedBox(height: 8),
            Wrap(
              spacing: 7,
              runSpacing: 7,
              children: [
                for (final Percent in Options)
                  GestureDetector(
                    onTap: _CanInput
                        ? () {
                            if (ScaleState.Current == Percent) {
                              return;
                            }
                            HapticCue.Detent();
                            _HostScale.value = (
                              Current: Percent,
                              Recommended: ScaleState.Recommended,
                              Values: ScaleState.Values,
                            );
                            _Active?.RequestScreenScaleSet(Percent);
                          }
                        : null,
                    child: AnimatedContainer(
                      duration: const Duration(milliseconds: 150),
                      padding: const EdgeInsets.symmetric(
                        horizontal: 12,
                        vertical: 7,
                      ),
                      decoration: BoxDecoration(
                        color: ScaleState.Current == Percent
                            ? _Colors.Selected
                            : _Colors.Surface,
                        borderRadius: BorderRadius.circular(10),
                        border: Border.all(
                          color: ScaleState.Current == Percent
                              ? _Colors.Accent
                              : _Colors.Line,
                        ),
                      ),
                      child: Text(
                        ScaleState.Recommended == Percent
                            ? '$Percent% 推荐'
                            : '$Percent%',
                        style: TextStyle(
                          color: !_CanInput
                              ? _Colors.Disabled
                              : ScaleState.Current == Percent
                              ? _Colors.Accent
                              : _Colors.Muted,
                          fontSize: 12.5,
                          fontWeight: ScaleState.Current == Percent
                              ? FontWeight.w600
                              : FontWeight.w500,
                          fontFeatures: const [FontFeature.tabularFigures()],
                        ),
                      ),
                    ),
                  ),
              ],
            ),
          ],
        );
      },
    ),
    const SizedBox(height: 10),
  ];

  List<Widget> _BuildSessionSwitchesSection(
    BuildContext PanelCtx,
    StateSetter SetLocal,
  ) => [
    // 其他会话开关
    if (_Group != _ControlGroup.Tools && _Group != _ControlGroup.Picture)
      Material(
        color: _Colors.Surface,
        clipBehavior: Clip.antiAlias,
        borderRadius: BorderRadius.circular(17),
        child: Column(
          children: [
            if (_Group == _ControlGroup.Sound) ...[
              SessionSwitchRow(
                Glyph: _UsingNative && _HostAudioEnabled
                    ? Icons.volume_up_outlined
                    : Icons.volume_off_outlined,
                Title: '电脑声音',
                Note: _UsingNative ? null : '需要原生直连',
                Value: _UsingNative && _HostAudioEnabled,
                OnChanged: !_UsingNative
                    ? null
                    : (V) {
                        HapticCue.Toggle(V);
                        SetLocal(() => _HostAudioEnabled = V);
                        _SetState(() => _HostAudioEnabled = V);
                        if (_UsingNative) {
                          NativeDesktopBridge.SetAudioEnabled(V);
                        }
                        unawaited(_SaveViewport());
                      },
              ),
              Divider(
                color: _Colors.Line,
                height: 1,
                indent: 47,
                endIndent: 14,
              ),
              SessionSwitchRow(
                Glyph: _MicMuted
                    ? Icons.mic_off_outlined
                    : Icons.mic_none_rounded,
                Title: '麦克风',
                Note: !_UsingNative
                    ? '需要原生直连'
                    : _Viewing
                    ? '仅观看时暂停'
                    : _MicIssue,
                Value: _UsingNative && !_MicMuted,
                OnChanged: !_CanInput || !_UsingNative || _MicPending
                    ? null
                    : (V) async {
                        if (_MicPending) return;
                        SetLocal(() {
                          _MicPending = true;
                          _MicIssue = null;
                        });
                        try {
                          await _ToggleMic();
                          if (mounted && _CanInput) {
                            if (_MicMuted == !V) {
                              HapticCue.Toggle(V);
                            } else {
                              _MicIssue ??= '麦克风状态未改变，请检查权限';
                            }
                          }
                        } on PlatformException {
                          _MicIssue = '麦克风不可用，请检查权限';
                        } finally {
                          _MicPending = false;
                          if (PanelCtx.mounted) SetLocal(() {});
                        }
                      },
              ),
            ],
            if (_Group == _ControlGroup.Input) ...[
              SessionSwitchRow(
                Glyph: Icons.visibility_outlined,
                Title: widget.ViewOnly ? '仅观看 · 当前连接只读' : '仅观看',
                Value: _Viewing,
                OnChanged: widget.ViewOnly || !_Ready || _ChangingMode
                    ? null
                    : (V) {
                        Navigator.pop(PanelCtx);
                        unawaited(_SetWatching(V));
                      },
              ),
              if (!_Viewing && _Trackpad)
                Divider(
                  color: _Colors.Line,
                  height: 1,
                  indent: 47,
                  endIndent: 14,
                ),
            ],
            if (_Group == _ControlGroup.Input && !_Viewing && _Trackpad)
              SessionSwitchRow(
                Glyph: Icons.near_me_outlined,
                Title: '指针自动跟随',
                Value: _Follow,
                OnChanged: (V) async {
                  SetLocal(() => _Follow = V);
                  if (!_UsingNative) await _ApplyViewport();
                  await _SaveViewport();
                },
              ),
            if (_Group == _ControlGroup.Safety) ...[
              SessionSwitchRow(
                Glyph: Icons.content_paste_rounded,
                Title: '剪贴板同步',
                Note: _Viewing ? '仅观看时暂停' : null,
                Value: _ClipboardEnabled && !_Viewing,
                OnChanged: !_CanInput
                    ? null
                    : (Value) {
                        SetLocal(() => _ClipboardEnabled = Value);
                        ++_InputVersion;
                        unawaited(_SaveViewport());
                      },
              ),
              if (!_Viewing) ...[
                Divider(
                  color: _Colors.Line,
                  height: 1,
                  indent: 47,
                  endIndent: 14,
                ),
                SessionSwitchRow(
                  Glyph: Icons.visibility_off_outlined,
                  Title: '隐私屏',
                  Note: '远控时让电脑屏幕变黑',
                  Value: _PrivacyBlank,
                  OnChanged: _CanInput
                      ? (V) {
                          SetLocal(() => _PrivacyBlank = V);
                          _SetState(() => _PrivacyBlank = V);
                          _Active?.RequestPrivacy(
                            BlankDisplay: _PrivacyBlank,
                            LockOnDisconnect: _LockOnDisconnect,
                          );
                        }
                      : null,
                ),
                Divider(
                  color: _Colors.Line,
                  height: 1,
                  indent: 47,
                  endIndent: 14,
                ),
                SessionSwitchRow(
                  Glyph: Icons.lock_outline_rounded,
                  Title: '断开后锁屏',
                  Value: _LockOnDisconnect,
                  OnChanged: _CanInput
                      ? (V) {
                          SetLocal(() => _LockOnDisconnect = V);
                          _SetState(() => _LockOnDisconnect = V);
                          _Active?.RequestPrivacy(
                            BlankDisplay: _PrivacyBlank,
                            LockOnDisconnect: _LockOnDisconnect,
                          );
                        }
                      : null,
                ),
              ],
              if (widget.Peer.Relay != null) ...[
                Divider(
                  color: _Colors.Line,
                  height: 1,
                  indent: 47,
                  endIndent: 14,
                ),
                SessionSwitchRow(
                  Glyph: Icons.hub_outlined,
                  Title: 'TURN TLS 中继',
                  Value: _UseTls,
                  OnChanged: (V) {
                    SetLocal(() => _UseTls = V);
                    _SetState(() => _UseTls = V);
                    Navigator.pop(PanelCtx);
                    _ReconnectAfterPause('正在切换中继路线…');
                  },
                ),
              ],
            ],
          ],
        ),
      ),
    if (_Group == _ControlGroup.Tools && !_Viewing) ...[
      OutlinedButton.icon(
        style: OutlinedButton.styleFrom(
          backgroundColor: _Colors.Surface,
          foregroundColor: _Colors.Accent,
          side: BorderSide.none,
          minimumSize: const Size(0, 48),
          shape: RoundedRectangleBorder(
            borderRadius: BorderRadius.circular(12),
          ),
        ),
        onPressed: _CanInput
            ? () {
                Navigator.pop(PanelCtx);
                unawaited(
                  ShowGameHubSheet(
                    Context: context,
                    Peer: widget.Peer,
                    Identity: widget.Identity,
                    HighRefresh120: _TargetFps > 60,
                    OnHighRefreshChanged: (V) {
                      final NextTarget = V ? 144 : 60;
                      if (_TargetFps == NextTarget) return;
                      _SetState(() => _TargetFps = NextTarget);
                      unawaited(_SaveDesktopPrefs());
                      _ReconnectAfterPause(V ? '正在开启高刷模式…' : '正在切换至 60 Hz…');
                    },
                    OnOpenOverlayConfig: () => unawaited(_GameMenu('choose')),
                    OnRestoreDesktopInput: () => unawaited(_GameMenu('exit')),
                    StatsSummary: _Telemetry.value.Stats,
                  ),
                );
              }
            : null,
        icon: const Icon(Icons.sports_esports_outlined, size: 17),
        label: const Text('游戏虚拟键位'),
      ),
    ],
    if (_Group == _ControlGroup.Picture && _Power.isNotEmpty) ...[
      const SizedBox(height: 12),
      Text(
        '$_Power${_ExtendedDisplayActive ? ' · 虚拟扩展屏' : ''}',
        textAlign: TextAlign.center,
        style: TextStyle(color: _Colors.Muted, fontSize: 11),
      ),
    ],
  ];

  Widget _BuildResolutionRow({
    required _ResolutionPreset Preset,
    required bool Selected,
    required VoidCallback OnTap,
  }) => InkWell(
    onTap: OnTap,
    child: Container(
      padding: const EdgeInsets.symmetric(horizontal: 14, vertical: 11),
      color: Selected
          ? _Colors.Accent.withValues(alpha: 0.14)
          : Colors.transparent,
      child: Row(
        children: [
          Expanded(
            child: Wrap(
              crossAxisAlignment: WrapCrossAlignment.center,
              spacing: 8,
              children: [
                Text(
                  Preset.Label,
                  style: TextStyle(
                    color: _Colors.Ink,
                    fontSize: 14,
                    fontWeight: Selected ? FontWeight.w700 : FontWeight.w500,
                    fontFeatures: const [FontFeature.tabularFigures()],
                  ),
                ),
                Text(
                  Preset.Note,
                  maxLines: 1,
                  overflow: TextOverflow.ellipsis,
                  style: TextStyle(
                    color: Preset.IsPhoneMatch ? _Colors.Accent : _Colors.Muted,
                    fontSize: 11.5,
                  ),
                ),
              ],
            ),
          ),
          if (Selected)
            Icon(Icons.check_circle_rounded, color: _Colors.Accent, size: 18)
          else
            const SizedBox(width: 18),
        ],
      ),
    ),
  );

  Widget _PerformanceControls(StateSetter SetLocal) => Material(
    color: _Colors.Surface,
    borderRadius: BorderRadius.circular(18),
    clipBehavior: Clip.antiAlias,
    child: Column(
      children: [
        SessionSwitchRow(
          Glyph: Icons.speed_rounded,
          Title: '性能图层',
          Value: _ShowPerfHud,
          OnChanged: (Next) {
            HapticCue.Toggle(Next);
            _SetState(() => _ShowPerfHud = Next);
            SetLocal(() {});
            unawaited(_SaveViewport());
          },
        ),
        if (_ShowPerfHud)
          Padding(
            padding: const EdgeInsets.fromLTRB(10, 0, 10, 10),
            child: _BuildSegmentRow<bool>(
              Items: const [(false, '精简 · 顶部'), (true, '详细 · 左上角')],
              Selected: _DetailedHud,
              OnSelect: (Next) {
                if (_DetailedHud == Next) return;
                HapticCue.Detent();
                _SetState(() => _DetailedHud = Next);
                SetLocal(() {});
                unawaited(_SaveViewport());
              },
            ),
          ),
      ],
    ),
  );
}
