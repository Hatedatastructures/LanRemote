part of 'mobile_home.dart';

extension _HomeProfileTab on _MobileHomeState {
  // ================= TAB 3：我的（手机开放式菜单 / 平板双栏常驻设置台） =================
  Widget _ProfileTab(
    BuildContext Context, {
    bool IsWide = false,
    bool IsMedium = false,
  }) {
    final Dark = Theme.of(Context).brightness == Brightness.dark;
    final Accent = ColorOsPalette.Accent(Dark);
    final Ink = ColorOsPalette.Ink(Dark);
    final Muted = ColorOsPalette.Muted(Dark);
    final Hairline = ColorOsPalette.Hairline(Dark);

    Widget BuildMenuColumn({required bool Split}) {
      final AccountSelected = Split && _ProfileSubPane == 'account';
      return ListView(
        key: const PageStorageKey('profile-scroll'),
        padding: EdgeInsets.fromLTRB(
          Split ? 0 : 16,
          18,
          Split ? 0 : 16,
          Split ? 32 : 112,
        ),
        children: [
          if (Split)
            Padding(
              padding: const EdgeInsets.fromLTRB(4, 0, 4, 18),
              child: Text(
                '我的',
                style: TextStyle(
                  fontSize: 28,
                  fontWeight: FontWeight.w700,
                  color: Ink,
                  letterSpacing: -0.4,
                ),
              ),
            ),
          // 顶部个人头像栏（带真实阻尼按压反馈，平板双栏点击直接在右侧打开同账号配置）
          SpringPressable(
            OnTap: Split
                ? () {
                    HapticCue.Detent();
                    _SetState(() => _ProfileSubPane = 'account');
                  }
                : _SaveAccountName,
            PressedScale: 0.975,
            BorderRadiusValue: 20,
            Child: AnimatedContainer(
              duration: const Duration(milliseconds: 160),
              padding: EdgeInsets.fromLTRB(
                Split ? 16 : 4,
                Split ? 14 : 4,
                Split ? 10 : 4,
                Split ? 14 : 22,
              ),
              margin: EdgeInsets.only(bottom: Split ? 16 : 0),
              decoration: Split
                  ? BoxDecoration(
                      color: AccountSelected
                          ? Accent.withValues(alpha: Dark ? 0.18 : 0.10)
                          : ColorOsPalette.Surface(Dark),
                      borderRadius: BorderRadius.circular(22),
                      border: Border.all(
                        color: AccountSelected
                            ? Accent.withValues(alpha: Dark ? 0.42 : 0.30)
                            : (Dark
                                  ? Colors.white.withValues(alpha: 0.06)
                                  : Colors.black.withValues(alpha: 0.04)),
                        width: AccountSelected ? 1.1 : 0.65,
                      ),
                      boxShadow: [
                        BoxShadow(
                          color: Colors.black.withValues(
                            alpha: Dark ? 0.20 : 0.04,
                          ),
                          blurRadius: 16,
                          spreadRadius: -3,
                          offset: const Offset(0, 6),
                        ),
                      ],
                    )
                  : null,
              child: Row(
                children: [
                  Container(
                    width: Split ? 48 : 64,
                    height: Split ? 48 : 64,
                    decoration: BoxDecoration(
                      shape: BoxShape.circle,
                      color: Accent,
                    ),
                    child: Center(
                      child: _AccountName.isNotEmpty
                          ? Text(
                              _AccountName.characters.first.toUpperCase(),
                              style: TextStyle(
                                color: Colors.white,
                                fontSize: Split ? 20 : 26,
                                fontWeight: FontWeight.w700,
                              ),
                            )
                          : Icon(
                              Icons.person_rounded,
                              color: Colors.white,
                              size: Split ? 25 : 34,
                            ),
                    ),
                  ),
                  const SizedBox(width: 14),
                  Expanded(
                    child: Column(
                      crossAxisAlignment: CrossAxisAlignment.start,
                      children: [
                        Text(
                          _AccountName.isEmpty ? '点击登录同账号' : _AccountName,
                          maxLines: 1,
                          overflow: TextOverflow.ellipsis,
                          style: TextStyle(
                            fontSize: Split ? 16.5 : 21,
                            fontWeight: FontWeight.w700,
                            color: Ink,
                          ),
                        ),
                        const SizedBox(height: 3),
                        Row(
                          children: [
                            Flexible(
                              child: Text(
                                _AccountTag.isNotEmpty
                                    ? '同账号免批准直连已就绪'
                                    : '离线同账号直连',
                                maxLines: 1,
                                overflow: TextOverflow.ellipsis,
                                style: TextStyle(
                                  fontSize: Split ? 12.5 : 13.5,
                                  color: Muted,
                                ),
                              ),
                            ),
                            if (!Split)
                              Icon(
                                Icons.chevron_right_rounded,
                                size: 16,
                                color: Muted,
                              ),
                          ],
                        ),
                      ],
                    ),
                  ),
                  IconButton(
                    tooltip: '扫一扫添加电脑',
                    onPressed: _Busy ? null : _ScanAndAdd,
                    icon: Icon(
                      Icons.qr_code_scanner_rounded,
                      color: Ink,
                      size: Split ? 21 : 24,
                    ),
                  ),
                ],
              ),
            ),
          ),

          // 板块一：连接与安全
          const ColorOsSectionTitle('连接与安全'),
          LuminousGlassCard(
            Radius: 22,
            Padding: EdgeInsets.zero,
            Margin: const EdgeInsets.only(bottom: 14),
            Child: Column(
              children: [
                _UuMenuRow(
                  Glyph: ColorOsGlyph.Relay,
                  Tone: Accent,
                  Title: '自建中继服务',
                  Subtitle: _Relay == null
                      ? '未配置'
                      : '${_Relay!.Address}:${_Relay!.Port}',
                  Ink: Ink,
                  Muted: Muted,
                  Selected: Split && _ProfileSubPane == 'relay',
                  OnTap: _Identity == null || _Busy
                      ? null
                      : Split
                      ? () {
                          HapticCue.Detent();
                          _SetState(() => _ProfileSubPane = 'relay');
                        }
                      : () async {
                          await Navigator.push(
                            Context,
                            ColorOsPageRoute(
                              (_) => RelayPage(_Identity!, _Relay, _Store),
                            ),
                          );
                          if (mounted) await _Load();
                        },
                ),
                if (_Identity != null) ...[
                  Divider(
                    height: 0.5,
                    thickness: 0.5,
                    indent: 66,
                    color: Hairline,
                  ),
                  _UuMenuRow(
                    Glyph: ColorOsGlyph.Fingerprint,
                    Tone: ColorOsPalette.AccentGray(Dark),
                    Title: '本机证书指纹',
                    Subtitle: Split
                        ? null
                        : '${_Identity!.Fingerprint.toUpperCase().substring(0, 12)}…',
                    Ink: Ink,
                    Muted: Muted,
                    Selected: Split && _ProfileSubPane == 'fingerprint',
                    OnTap: Split
                        ? () {
                            HapticCue.Detent();
                            _SetState(() => _ProfileSubPane = 'fingerprint');
                          }
                        : () => Navigator.push(
                            Context,
                            ColorOsPageRoute(
                              (_) => FingerprintPage(Identity: _Identity!),
                            ),
                          ),
                  ),
                ],
              ],
            ),
          ),

          // 板块二：系统与设置
          const ColorOsSectionTitle('通用'),
          LuminousGlassCard(
            Radius: 22,
            Padding: EdgeInsets.zero,
            Margin: const EdgeInsets.only(bottom: 12),
            Child: ColorOsSettingRow(
              Glyph: ColorOsGlyph.Tasks,
              Tone: Accent,
              Title: '任务中心',
              Subtitle: '终端任务与文件传输',
              OnTap: () => unawaited(_ShowTasks()),
            ),
          ),
          LuminousGlassCard(
            Radius: 22,
            Padding: EdgeInsets.zero,
            Margin: EdgeInsets.zero,
            Child: _UuMenuRow(
              Glyph: ColorOsGlyph.Settings,
              Tone: ColorOsPalette.AccentGray(Dark),
              Title: '设置',
              Subtitle: Split ? null : '外观、安全与通知',
              Ink: Ink,
              Muted: Muted,
              Selected: Split && _ProfileSubPane == 'settings',
              OnTap: Split
                  ? () {
                      HapticCue.Detent();
                      _SetState(() => _ProfileSubPane = 'settings');
                    }
                  : () => _SetState(() => _SettingsOpen = true),
            ),
          ),
        ],
      );
    }

    if (IsWide) {
      // 黄金比例 46:54 居中平衡双栏（告别左窄右宽失衡与刺眼竖线，左右顶标题严格同基线对齐）
      return SafeArea(
        left: false,
        bottom: false,
        child: Padding(
          padding: const EdgeInsets.symmetric(horizontal: 28),
          child: Center(
            child: ConstrainedBox(
              constraints: const BoxConstraints(maxWidth: 960),
              child: Row(
                crossAxisAlignment: CrossAxisAlignment.stretch,
                children: [
                  Expanded(flex: 46, child: BuildMenuColumn(Split: true)),
                  const SizedBox(width: 28),
                  Expanded(
                    flex: 54,
                    child: AnimatedSwitcher(
                      duration: const Duration(milliseconds: 200),
                      switchInCurve: const Cubic(0.22, 1.0, 0.36, 1.0),
                      switchOutCurve: Curves.easeInCubic,
                      child: KeyedSubtree(
                        key: ValueKey('profile_pane_$_ProfileSubPane'),
                        child: _BuildProfileSubPane(),
                      ),
                    ),
                  ),
                ],
              ),
            ),
          ),
        ),
      );
    }

    final Menu = BuildMenuColumn(Split: false);
    return SafeArea(
      bottom: false,
      child: IsMedium
          ? Center(
              child: ConstrainedBox(
                constraints: const BoxConstraints(maxWidth: 560),
                child: Menu,
              ),
            )
          : Menu,
    );
  }

  MobileSettingsPage _BuildSettingsPage({required bool Embedded}) =>
      MobileSettingsPage(
        OnOpenPhoneHost: () => _ShowDetail(const PhoneHostPage()),
        LockedOnLeave: widget.LockedOnLeave,
        OnToggleLock: widget.ToggleLock,
        HapticsEnabled: _HapticsEnabled,
        OnToggleHaptics: (Value) {
          _SetState(() => _HapticsEnabled = Value);
          HapticCue.Enabled = Value;
          unawaited(
            _Store.UpdateMap('preferences', (Fields) {
              Fields['haptics'] = Value;
            }).catchError((Object _) {}),
          );
        },
        NotificationsEnabled: _Tasks.NotificationsEnabled,
        OnToggleNotifications: () async {
          await _Tasks.EnableNotifications();
          _SetState(() {});
        },
        Embedded: Embedded,
      );

  Widget _BuildProfileSubPane() {
    switch (_ProfileSubPane) {
      case 'account':
        return AccountPage(
          InitialName: _AccountName,
          InitialSecretHex: _AccountSecretHex,
          PairedCount: _Devices.length,
          Identity: _Identity,
          Embedded: true,
          OnSaved: (Saved) => unawaited(_ApplyAccountResult(Saved)),
        );
      case 'relay':
        if (_Identity != null) {
          return RelayPage(
            _Identity!,
            _Relay,
            _Store,
            Embedded: true,
            OnSaved: () => unawaited(_Load()),
          );
        }
        return _BuildSettingsPage(Embedded: true);
      case 'fingerprint':
        if (_Identity != null) {
          return FingerprintPage(Identity: _Identity!, Embedded: true);
        }
        return _BuildSettingsPage(Embedded: true);
      default:
        return _BuildSettingsPage(Embedded: true);
    }
  }
}

class _UuMenuRow extends StatelessWidget {
  const _UuMenuRow({
    required this.Glyph,
    required this.Tone,
    required this.Title,
    this.Subtitle,
    required this.Ink,
    required this.Muted,
    this.Selected = false,
    this.OnTap,
  });

  final ColorOsGlyph Glyph;
  final Color Tone;
  final String Title;
  final String? Subtitle;
  final Color Ink;
  final Color Muted;
  final bool Selected;
  final VoidCallback? OnTap;

  @override
  Widget build(BuildContext Context) {
    final Dark = Theme.of(Context).brightness == Brightness.dark;
    final Accent = ColorOsPalette.Accent(Dark);
    return InkWell(
      onTap: OnTap,
      child: AnimatedContainer(
        duration: const Duration(milliseconds: 160),
        color: Selected
            ? Accent.withValues(alpha: Dark ? 0.18 : 0.09)
            : Colors.transparent,
        padding: const EdgeInsets.symmetric(horizontal: 16, vertical: 13),
        child: Row(
          children: [
            LuminousIconBadge(
              Glyph: Glyph,
              Tone: Selected ? Accent : Tone,
              Size: 36,
            ),
            const SizedBox(width: 14),
            Expanded(
              child: Text(
                Title,
                style: TextStyle(
                  fontSize: 15.5,
                  fontWeight: Selected ? FontWeight.w600 : FontWeight.w500,
                  color: Selected ? Accent : Ink,
                ),
              ),
            ),
            if (Subtitle != null) ...[
              Text(
                Subtitle!,
                maxLines: 1,
                overflow: TextOverflow.ellipsis,
                style: TextStyle(fontSize: 13, color: Muted),
              ),
              const SizedBox(width: 6),
            ],
            ColorOsIcon(
              ColorOsGlyph.ChevronRight,
              ColorValue: Selected ? Accent : Muted,
              Size: 17,
              Filled: false,
            ),
          ],
        ),
      ),
    );
  }
}
