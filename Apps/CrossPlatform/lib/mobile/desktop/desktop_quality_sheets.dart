part of 'desktop_page.dart';

extension _DesktopQualitySheets on _MobileDesktopPageState {
  List<Widget> _BuildQualityControlsSection(
    BuildContext PanelCtx,
    StateSetter SetLocal,
  ) => [
    // 帧率挡位：30 / 60 / 144（屏幕不支持 144Hz 时自动显示屏幕最高刷新率）
    const Text(
      '帧率挡位',
      style: TextStyle(
        color: _Muted,
        fontSize: 12,
        fontWeight: FontWeight.w600,
      ),
    ),
    const SizedBox(height: 8),
    _BuildSegmentRow<int>(
      Items: [
        for (final Rate in _BuildFpsTiers()) (Rate, '$Rate Hz'),
      ],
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
    const SizedBox(height: 14),

    // 码率挡位与实时滑块（局域网原生直连实时热切，无需重连）
    Row(
      mainAxisAlignment: MainAxisAlignment.spaceBetween,
      children: [
        const Text(
          '串流码率',
          style: TextStyle(
            color: _Muted,
            fontSize: 12,
            fontWeight: FontWeight.w600,
          ),
        ),
        Text(
          _BitrateKbps == 0
              ? '自动自适应 · 高帧优先'
              : '${(_BitrateKbps / 1000).round()} Mbps${_UsingNative ? ' · 实时生效' : ''}',
          style: const TextStyle(
            color: _Muted,
            fontSize: 11.5,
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
                color: _BitrateKbps == Preset.$1 ? _UuBlue : _GroupBg,
                borderRadius: BorderRadius.circular(10),
                border: Border.all(
                  color: _BitrateKbps == Preset.$1 ? _UuBlue : _Hairline,
                ),
              ),
              child: Text(
                Preset.$2,
                style: TextStyle(
                  color:
                      _BitrateKbps == Preset.$1 ? Colors.white : Colors.white70,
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
        activeTrackColor: _UuBlue,
        inactiveTrackColor: Colors.white12,
        thumbColor: Colors.white,
        overlayColor: _UuBlue.withValues(alpha: 0.2),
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
    const SizedBox(height: 10),

    // 性能模式：默认普通模式（按需帧率 + 低延迟 VBR）；可独立或组合实时开启帧率打满 / 码率打满
    Row(
      mainAxisAlignment: MainAxisAlignment.spaceBetween,
      children: [
        const Text(
          '性能模式',
          style: TextStyle(
            color: _Muted,
            fontSize: 12,
            fontWeight: FontWeight.w600,
          ),
        ),
        Text(
          (!_PerfFullFps && !_PerfFullBitrate)
              ? '普通模式 · 按需省流'
              : '${_PerfFullFps ? '满帧' : ''}${_PerfFullFps && _PerfFullBitrate ? ' + ' : ''}${_PerfFullBitrate ? '满码率' : ''} · 实时生效',
          style: const TextStyle(color: _Muted, fontSize: 11.5),
        ),
      ],
    ),
    const SizedBox(height: 8),
    Wrap(
      spacing: 7,
      runSpacing: 7,
      children: [
        for (final Entry in [
          (
            '普通模式',
            !_PerfFullFps && !_PerfFullBitrate,
            () {
              if (!_PerfFullFps && !_PerfFullBitrate) return;
              HapticCue.Detent();
              SetLocal(() {
                _PerfFullFps = false;
                _PerfFullBitrate = false;
              });
              _SetState(() {
                _PerfFullFps = false;
                _PerfFullBitrate = false;
              });
              unawaited(_SaveDesktopPrefs());
              if (_UsingNative && _Ready) {
                NativeDesktopBridge.SetStreamPerformance(
                  FullFps: false,
                  FullBitrate: false,
                );
              }
            },
          ),
          (
            '帧率实时打满',
            _PerfFullFps,
            () {
              HapticCue.Toggle(!_PerfFullFps);
              final Next = !_PerfFullFps;
              SetLocal(() => _PerfFullFps = Next);
              _SetState(() => _PerfFullFps = Next);
              unawaited(_SaveDesktopPrefs());
              if (_UsingNative && _Ready) {
                NativeDesktopBridge.SetStreamPerformance(
                  FullFps: Next,
                  FullBitrate: _PerfFullBitrate,
                );
              }
            },
          ),
          (
            '码率实时打满',
            _PerfFullBitrate,
            () {
              HapticCue.Toggle(!_PerfFullBitrate);
              final Next = !_PerfFullBitrate;
              SetLocal(() => _PerfFullBitrate = Next);
              _SetState(() => _PerfFullBitrate = Next);
              unawaited(_SaveDesktopPrefs());
              if (_UsingNative && _Ready) {
                NativeDesktopBridge.SetStreamPerformance(
                  FullFps: _PerfFullFps,
                  FullBitrate: Next,
                );
              }
            },
          ),
        ])
          GestureDetector(
            onTap: Entry.$3,
            child: AnimatedContainer(
              duration: const Duration(milliseconds: 150),
              padding: const EdgeInsets.symmetric(
                horizontal: 11.5,
                vertical: 6.5,
              ),
              decoration: BoxDecoration(
                color: Entry.$2 ? _UuBlue : _GroupBg,
                borderRadius: BorderRadius.circular(10),
                border: Border.all(color: Entry.$2 ? _UuBlue : _Hairline),
              ),
              child: Text(
                Entry.$1,
                style: TextStyle(
                  color: Entry.$2 ? Colors.white : Colors.white70,
                  fontSize: 12,
                  fontWeight: Entry.$2 ? FontWeight.w600 : FontWeight.w500,
                ),
              ),
            ),
          ),
      ],
    ),
    const SizedBox(height: 14),

    // 硬件编码格式（H.265 同码率清晰度提升约 45% 且更省无线带宽）
    const Text(
      '编码格式',
      style: TextStyle(
        color: _Muted,
        fontSize: 12,
        fontWeight: FontWeight.w600,
      ),
    ),
    const SizedBox(height: 8),
    _BuildSegmentRow<bool>(
      Items: const [(true, 'H.265 (HEVC 推荐)'), (false, 'H.264 (兼容)')],
      Selected: _PreferHevc,
      OnSelect: (Hevc) {
        if (_PreferHevc == Hevc) return;
        HapticCue.Detent();
        SetLocal(() => _PreferHevc = Hevc);
        _SetState(() => _PreferHevc = Hevc);
        unawaited(_SaveDesktopPrefs());
        Navigator.pop(PanelCtx);
        _ReconnectAfterPause(
          Hevc ? '正在切换 H.265 硬件编码…' : '正在切换 H.264 编码…',
        );
      },
    ),
    const SizedBox(height: 14),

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
            Row(
              mainAxisAlignment: MainAxisAlignment.spaceBetween,
              children: [
                const Text(
                  '被控端系统缩放',
                  style: TextStyle(
                    color: _Muted,
                    fontSize: 12,
                    fontWeight: FontWeight.w600,
                  ),
                ),
                Text(
                  ScaleState.Current > 0
                      ? '当前 ${ScaleState.Current}% · 断开自动恢复'
                      : '实时生效 · 断开自动恢复',
                  style: const TextStyle(
                    color: _Muted,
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
                    onTap: _Ready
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
                            ? _UuBlue
                            : _GroupBg,
                        borderRadius: BorderRadius.circular(10),
                        border: Border.all(
                          color: ScaleState.Current == Percent
                              ? _UuBlue
                              : _Hairline,
                        ),
                      ),
                      child: Text(
                        ScaleState.Recommended == Percent
                            ? '$Percent% 推荐'
                            : '$Percent%',
                        style: TextStyle(
                          color: !_Ready
                              ? const Color(0xFF475569)
                              : ScaleState.Current == Percent
                              ? Colors.white
                              : Colors.white70,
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
    const SizedBox(height: 14),

    // 画面填充模式
    const Text(
      '画面填充',
      style: TextStyle(
        color: _Muted,
        fontSize: 12,
        fontWeight: FontWeight.w600,
      ),
    ),
    const SizedBox(height: 8),
    _BuildSegmentRow<String>(
      Items: const [('fit', '适应画面'), ('cover', '铺满全屏'), ('pixel', '原始 1:1')],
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
  ];

  List<Widget> _BuildSessionSwitchesSection(
    BuildContext PanelCtx,
    StateSetter SetLocal,
  ) => [
    // 其他会话开关
    Container(
      decoration: BoxDecoration(
        color: _GroupBg,
        borderRadius: BorderRadius.circular(14),
        border: Border.all(color: _Hairline),
      ),
      child: Column(
        children: [
          _BuildCompactSwitch(
            Title: '电脑声音（实时低延迟音频）',
            Value: _HostAudioEnabled,
            OnChanged: (V) {
              HapticCue.Toggle(V);
              SetLocal(() => _HostAudioEnabled = V);
              _SetState(() => _HostAudioEnabled = V);
              if (_UsingNative) {
                NativeDesktopBridge.SetAudioEnabled(V);
              }
              unawaited(_SaveViewport());
            },
          ),
          const Divider(color: _Hairline, height: 1, indent: 14),
          _BuildCompactSwitch(
            Title: '双向语音麦克风（上行至电脑）',
            Value: !_MicMuted,
            OnChanged: _Ready
                ? (V) async {
                    HapticCue.Toggle(V);
                    await _ToggleMic();
                    if (PanelCtx.mounted) SetLocal(() {});
                  }
                : null,
          ),
          const Divider(color: _Hairline, height: 1, indent: 14),
          _BuildCompactSwitch(
            Title: '实时性能浮窗（帧率 / 延迟 / 码率）',
            Value: _ShowPerfHud,
            OnChanged: (V) {
              HapticCue.Toggle(V);
              SetLocal(() => _ShowPerfHud = V);
              _SetState(() => _ShowPerfHud = V);
              unawaited(_SaveViewport());
            },
          ),
          const Divider(color: _Hairline, height: 1, indent: 14),
          _BuildCompactSwitch(
            Title: '指针自动跟随',
            Value: _Follow,
            OnChanged: (V) async {
              SetLocal(() => _Follow = V);
              _SetState(() {});
              await _ApplyViewport();
              await _SaveViewport();
            },
          ),
          if (!widget.ViewOnly) ...[
            const Divider(color: _Hairline, height: 1, indent: 14),
            _BuildCompactSwitch(
              Title: '被控端隐私屏（黑屏防偷窥）',
              Value: _PrivacyBlank,
              OnChanged: _Ready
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
            const Divider(color: _Hairline, height: 1, indent: 14),
            _BuildCompactSwitch(
              Title: '断开后自动锁屏',
              Value: _LockOnDisconnect,
              OnChanged: _Ready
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
            const Divider(color: _Hairline, height: 1, indent: 14),
            _BuildCompactSwitch(
              Title: '使用 TURN TLS 穿透',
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
      ),
    ),
    if (!widget.ViewOnly) ...[
      const SizedBox(height: 12),
      OutlinedButton.icon(
        style: OutlinedButton.styleFrom(
          backgroundColor: _GroupBg,
          foregroundColor: Colors.white,
          side: const BorderSide(color: _Hairline),
          minimumSize: const Size(0, 42),
          shape: RoundedRectangleBorder(
            borderRadius: BorderRadius.circular(12),
          ),
        ),
        onPressed: _Ready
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
                      _ReconnectAfterPause(
                        V ? '正在开启高刷模式…' : '正在切换至 60 Hz…',
                      );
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
    if (_Power.isNotEmpty) ...[
      const SizedBox(height: 12),
      Text(
        '$_Power${_ExtendedDisplayActive ? ' · 虚拟扩展屏' : ''}',
        textAlign: TextAlign.center,
        style: const TextStyle(color: _Muted, fontSize: 11),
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
      color: Selected ? _UuBlue.withValues(alpha: 0.14) : Colors.transparent,
      child: Row(
        children: [
          Expanded(
            child: Row(
              children: [
                Text(
                  Preset.Label,
                  style: TextStyle(
                    color: Selected ? Colors.white : const Color(0xFFE2E8F0),
                    fontSize: 14,
                    fontWeight: Selected ? FontWeight.w700 : FontWeight.w500,
                    fontFeatures: const [FontFeature.tabularFigures()],
                  ),
                ),
                const SizedBox(width: 8),
                Flexible(
                  child: Text(
                    Preset.Note,
                    maxLines: 1,
                    overflow: TextOverflow.ellipsis,
                    style: TextStyle(
                      color: Preset.IsPhoneMatch
                          ? const Color(0xFF60A5FA)
                          : _Muted,
                      fontSize: 11.5,
                    ),
                  ),
                ),
              ],
            ),
          ),
          if (Selected)
            const Icon(Icons.check_circle_rounded, color: _UuBlue, size: 18)
          else
            const SizedBox(width: 18),
        ],
      ),
    ),
  );

  Widget _BuildCompactSwitch({
    required String Title,
    required bool Value,
    required ValueChanged<bool>? OnChanged,
  }) => Padding(
    padding: const EdgeInsets.fromLTRB(14, 4, 8, 4),
    child: Row(
      children: [
        Expanded(
          child: Text(
            Title,
            style: TextStyle(
              color: OnChanged == null ? _Muted : Colors.white,
              fontSize: 13.5,
            ),
          ),
        ),
        Switch.adaptive(
          value: Value,
          activeTrackColor: _UuBlue,
          onChanged: OnChanged,
        ),
      ],
    ),
  );
}
