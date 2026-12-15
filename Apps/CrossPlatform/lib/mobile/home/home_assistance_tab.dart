part of 'mobile_home.dart';

extension _HomeAssistanceTab on _MobileHomeState {
  /// 远程协助真实连接逻辑：支持 LR1/LR2 添加码、8 位中继码或匹配已配对主机 IP/名称直接进入远控。
  Future<void> _SubmitAssist() async {
    if (_AssistBusy || _Busy || _Identity == null) return;
    final Input = _AssistCode.text.trim();
    if (Input.isEmpty) {
      HapticCue.ErrorReject();
      _SetState(() => _Issue = '请输入对方电脑生成的添加码、8 位中继码或主机 IP。');
      return;
    }
    const Mode = '桌面';

    // 1. 直接匹配已配对主机的 IP 或名称
    final Matched = _Devices.where(
      (D) =>
          D.Address.toLowerCase() == Input.toLowerCase() ||
          D.Name.toLowerCase() == Input.toLowerCase(),
    ).toList();
    if (Matched.isNotEmpty) {
      await _ConfirmAssist(Matched, Mode);
      return;
    }

    // 2. 真实执行 LR1/LR2 添加码或 8 位中继码配对并立即进入远控
    _SetState(() {
      _AssistBusy = true;
      _Issue = '正在核验对方设备并建立安全连接…';
    });
    _AssistAttempt?.Cancel();
    final Attempt = _AssistAttempt = MobilePairing();
    try {
      void UpdateStatus(String Msg) {
        _SetState(() => _Issue = Msg);
      }

      late final PairedDevice Peer;
      if (RegExp(r'^\d{8}$').hasMatch(Input)) {
        if (_Relay == null) {
          throw const MobileIssue('使用 8 位中继码前，请先在「我的 → 自建中继服务」登记中继。');
        }
        Peer = await Attempt.Redeem(Input, _Relay!, _Identity!, UpdateStatus);
      } else if (Input.startsWith('LR1:') || Input.startsWith('LR2:')) {
        final Code = LanPairCode.Parse(Input);
        Peer = await Attempt.Pair(
          Code,
          _Identity!,
          UpdateStatus,
          Relay: _Relay,
        );
      } else {
        throw const MobileIssue(
          '未找到该已配对设备。请在电脑端「本机接收」复制完整添加码（LR1:/LR2: 或 8 位码）或点击扫码。',
        );
      }

      if (!mounted) return;
      final Merged = Peer.Merge(
        _Devices.where(
          (Other) => Other.Fingerprint == Peer.Fingerprint,
        ).firstOrNull,
      );
      await _Save([
        Merged,
        ..._Devices.where((Other) => Other.Fingerprint != Peer.Fingerprint),
      ]);
      if (!mounted || !identical(_AssistAttempt, Attempt)) return;
      _AssistCode.clear();
      _SetState(() => _Issue = null);
      HapticCue.Grab();
      await _ConfirmAssist([Merged], Mode);
    } catch (Error) {
      HapticCue.ErrorReject();
      _SetState(() => _Issue = ConnectionMessage(Error));
    } finally {
      if (identical(_AssistAttempt, Attempt)) _AssistAttempt = null;
      _SetState(() => _AssistBusy = false);
    }
  }

  PairedDevice? get _LastConnected =>
      _Devices.where((D) => D.Fingerprint == _RecentPeer).firstOrNull;

  Future<void> _ConfirmAssist(List<PairedDevice> Targets, String Mode) async {
    if (!mounted || _Confirming || _DesktopOpen) return;
    _Confirming = true;
    FocusManager.instance.primaryFocus?.unfocus();
    try {
      final Id = await showModalBottomSheet<String>(
        context: context,
        useSafeArea: true,
        showDragHandle: true,
        isScrollControlled: true,
        builder: (Sheet) => SafeArea(
          child: ListView(
            shrinkWrap: true,
            padding: const EdgeInsets.fromLTRB(12, 0, 12, 18),
            children: [
              ListTile(
                title: Text(
                  Targets.length > 1 ? '选择要连接的电脑' : '确认连接 · $Mode',
                  style: Theme.of(Sheet).textTheme.titleLarge,
                ),
              ),
              for (final Peer in Targets)
                ListTile(
                  leading: const Icon(Icons.computer_rounded),
                  title: Text(Peer.Name),
                  subtitle: Text(
                    '${Peer.Address}:${Peer.Port} · ${_Directory.DisplayStatus(Peer.Fingerprint)}\n${Peer.Fingerprint}',
                  ),
                  trailing: const Icon(Icons.chevron_right_rounded),
                  onTap: () => Navigator.pop(Sheet, Peer.Fingerprint),
                ),
            ],
          ),
        ),
      );
      if (!mounted || Id == null) return;
      final Peer = _Devices.where((D) => D.Fingerprint == Id).firstOrNull;
      if (Peer != null) _Open(Peer, Mode);
    } finally {
      _Confirming = false;
    }
  }

  void _ConnectRecent() {
    final Recent = _LastConnected;
    if (Recent == null) {
      _SetState(() => _Issue = '暂无最近连接记录，请先添加或扫码配对电脑。');
      return;
    }
    HapticCue.Grab();
    unawaited(_ConfirmAssist([Recent], _RecentTask ?? '桌面'));
  }

  // ================= TAB 2：远程协助（手机极简大卡片 / 平板居中对称双卡工作区） =================
  Widget _AssistTab(
    BuildContext Context, {
    bool IsWide = false,
    bool IsMedium = false,
  }) {
    final Dark = Theme.of(Context).brightness == Brightness.dark;
    final Accent = ColorOsPalette.Accent(Dark);
    final Subtle = ColorOsPalette.SurfaceSubtle(Dark);
    final Ink = ColorOsPalette.Ink(Dark);
    final Muted = ColorOsPalette.Muted(Dark);
    final Hairline = ColorOsPalette.Hairline(Dark);
    final HorizontalPad = IsWide ? 28.0 : (IsMedium ? 24.0 : 16.0);
    final RecentPeer = _LastConnected;
    final MainCard = LuminousGlassCard(
      Radius: 22,
      Padding: const EdgeInsets.fromLTRB(22, 24, 22, 22),
      Margin: EdgeInsets.zero,
      Child: ValueListenableBuilder<TextEditingValue>(
        valueListenable: _AssistCode,
        builder: (Context, Value, _) {
          final Ready = Value.text.trim().isNotEmpty && !_AssistBusy && !_Busy;
          return Column(
            crossAxisAlignment: CrossAxisAlignment.stretch,
            children: [
              Text(
                '远控伙伴设备',
                style: TextStyle(
                  fontSize: 19,
                  fontWeight: FontWeight.w700,
                  color: Ink,
                ),
              ),
              const SizedBox(height: 8),
              Text(
                '输入添加码、8 位中继码，或已配对电脑的名称、IP。',
                style: TextStyle(fontSize: 13.5, height: 1.5, color: Muted),
              ),
              const SizedBox(height: 22),
              Text(
                '伙伴的添加码 / 设备地址',
                style: TextStyle(
                  fontSize: 14,
                  fontWeight: FontWeight.w600,
                  color: Ink,
                ),
              ),
              const SizedBox(height: 10),
              TextField(
                controller: _AssistCode,
                enabled: !_AssistBusy,
                textInputAction: TextInputAction.go,
                onSubmitted: (_) => unawaited(_SubmitAssist()),
                style: TextStyle(fontSize: 15, color: Ink),
                decoration: InputDecoration(
                  hintText: '添加码、电脑名称或 IP',
                  hintStyle: TextStyle(color: Muted, fontSize: 14),
                  filled: true,
                  fillColor: Subtle,
                  contentPadding: const EdgeInsets.symmetric(
                    horizontal: 16,
                    vertical: 14,
                  ),
                  suffixIcon: Value.text.isNotEmpty
                      ? IconButton(
                          tooltip: '清空',
                          onPressed: _AssistCode.clear,
                          icon: Icon(
                            Icons.close_rounded,
                            size: 18,
                            color: Muted,
                          ),
                        )
                      : TextButton(
                          onPressed: () async {
                            final Clip = await Clipboard.getData(
                              Clipboard.kTextPlain,
                            );
                            final TextVal = Clip?.text?.trim() ?? '';
                            if (TextVal.isNotEmpty) {
                              _AssistCode.text = TextVal;
                              HapticCue.Tap();
                            }
                          },
                          child: Text(
                            '粘贴',
                            style: TextStyle(
                              fontSize: 13,
                              fontWeight: FontWeight.w600,
                              color: Accent,
                            ),
                          ),
                        ),
                  border: OutlineInputBorder(
                    borderRadius: BorderRadius.circular(14),
                    borderSide: BorderSide.none,
                  ),
                ),
              ),
              const SizedBox(height: 22),
              SizedBox(
                height: 48,
                child: FilledButton(
                  style: FilledButton.styleFrom(
                    backgroundColor: Ready
                        ? Accent
                        : Accent.withValues(alpha: Dark ? 0.28 : 0.35),
                    foregroundColor: Colors.white,
                    shape: RoundedRectangleBorder(
                      borderRadius: BorderRadius.circular(14),
                    ),
                  ),
                  onPressed: !Ready ? null : () => unawaited(_SubmitAssist()),
                  child: Text(
                    _AssistBusy ? '正在建立连接…' : '开始远控',
                    style: const TextStyle(
                      fontSize: 15.5,
                      fontWeight: FontWeight.w600,
                    ),
                  ),
                ),
              ),
              if (!IsWide) ...[
                const SizedBox(height: 18),
                Row(
                  mainAxisAlignment: MainAxisAlignment.center,
                  children: [
                    TextButton(
                      onPressed: RecentPeer == null || _AssistBusy
                          ? null
                          : _ConnectRecent,
                      child: Text(
                        '最近连接',
                        style: TextStyle(
                          color: Accent,
                          fontSize: 14,
                          fontWeight: FontWeight.w500,
                        ),
                      ),
                    ),
                    Container(
                      width: 1,
                      height: 14,
                      margin: const EdgeInsets.symmetric(horizontal: 14),
                      color: Hairline,
                    ),
                    TextButton(
                      onPressed: _Busy || _AssistBusy ? null : _ScanAndAdd,
                      child: Text(
                        '扫码添加',
                        style: TextStyle(
                          color: Accent,
                          fontSize: 14,
                          fontWeight: FontWeight.w500,
                        ),
                      ),
                    ),
                  ],
                ),
              ],
            ],
          );
        },
      ),
    );

    final TabletShortcuts = Column(
      crossAxisAlignment: CrossAxisAlignment.stretch,
      children: [
        LuminousGlassCard(
          Radius: 22,
          Padding: EdgeInsets.zero,
          Margin: EdgeInsets.zero,
          Child: Column(
            children: [
              InkWell(
                onTap: _Busy || _AssistBusy ? null : _ScanAndAdd,
                child: Padding(
                  padding: const EdgeInsets.fromLTRB(18, 18, 16, 18),
                  child: Row(
                    children: [
                      Container(
                        width: 42,
                        height: 42,
                        decoration: BoxDecoration(
                          color: Accent.withValues(alpha: Dark ? 0.20 : 0.11),
                          borderRadius: BorderRadius.circular(13),
                        ),
                        child: Icon(
                          Icons.qr_code_scanner_rounded,
                          color: Accent,
                          size: 21,
                        ),
                      ),
                      const SizedBox(width: 14),
                      Expanded(
                        child: Column(
                          crossAxisAlignment: CrossAxisAlignment.start,
                          children: [
                            Text(
                              '扫码添加',
                              style: TextStyle(
                                fontSize: 15.5,
                                fontWeight: FontWeight.w600,
                                color: Ink,
                              ),
                            ),
                            const SizedBox(height: 2),
                            Text(
                              '直接扫描电脑端二维码配对连接',
                              style: TextStyle(fontSize: 12.5, color: Muted),
                            ),
                          ],
                        ),
                      ),
                      ColorOsIcon(
                        ColorOsGlyph.ChevronRight,
                        ColorValue: Muted,
                        Size: 17,
                      ),
                    ],
                  ),
                ),
              ),
              Divider(height: 0.5, thickness: 0.5, indent: 72, color: Hairline),
              InkWell(
                onTap: RecentPeer == null || _AssistBusy
                    ? null
                    : _ConnectRecent,
                child: Padding(
                  padding: const EdgeInsets.fromLTRB(18, 18, 16, 18),
                  child: Row(
                    children: [
                      Container(
                        width: 42,
                        height: 42,
                        decoration: BoxDecoration(
                          color: Subtle,
                          borderRadius: BorderRadius.circular(13),
                        ),
                        child: Icon(
                          Icons.history_rounded,
                          color: Ink,
                          size: 21,
                        ),
                      ),
                      const SizedBox(width: 14),
                      Expanded(
                        child: Column(
                          crossAxisAlignment: CrossAxisAlignment.start,
                          children: [
                            Text(
                              '最近连接',
                              style: TextStyle(
                                fontSize: 15.5,
                                fontWeight: FontWeight.w600,
                                color: Ink,
                              ),
                            ),
                            const SizedBox(height: 2),
                            Text(
                              RecentPeer != null
                                  ? '${RecentPeer.Name} · ${RecentPeer.Address}'
                                  : '暂无最近连接记录',
                              maxLines: 1,
                              overflow: TextOverflow.ellipsis,
                              style: TextStyle(fontSize: 12.5, color: Muted),
                            ),
                          ],
                        ),
                      ),
                      ColorOsIcon(
                        ColorOsGlyph.ChevronRight,
                        ColorValue: Muted,
                        Size: 17,
                      ),
                    ],
                  ),
                ),
              ),
            ],
          ),
        ),
        const SizedBox(height: 12),
        Padding(
          padding: const EdgeInsets.symmetric(horizontal: 6),
          child: Text(
            '同账号局域网电脑无需输入添加码，可在「我的设备」中离线自动发现并免批准直连。',
            style: TextStyle(fontSize: 12.5, height: 1.5, color: Muted),
          ),
        ),
      ],
    );

    return SafeArea(
      left: !IsWide,
      bottom: false,
      child: Column(
        crossAxisAlignment: CrossAxisAlignment.stretch,
        children: [
          Padding(
            padding: EdgeInsets.fromLTRB(
              HorizontalPad + (IsWide ? 2 : 4),
              IsWide ? 18 : 14,
              HorizontalPad,
              12,
            ),
            child: Text(
              '远程协助',
              style: TextStyle(
                fontSize: IsWide ? 28 : 26,
                fontWeight: FontWeight.w700,
                color: Ink,
                letterSpacing: -0.4,
              ),
            ),
          ),
          Expanded(
            child: ListView(
              key: const PageStorageKey('assist-scroll'),
              padding: EdgeInsets.fromLTRB(
                HorizontalPad,
                IsWide ? 14 : 4,
                HorizontalPad,
                IsWide ? 36 : 112,
              ),
              children: [
                if (IsWide)
                  Center(
                    child: ConstrainedBox(
                      constraints: const BoxConstraints(maxWidth: 860),
                      child: Column(
                        crossAxisAlignment: CrossAxisAlignment.stretch,
                        children: [
                          if (_Issue != null) ...[
                            _NoticeBanner(Context, Accent),
                            const SizedBox(height: 14),
                          ],
                          Row(
                            crossAxisAlignment: CrossAxisAlignment.start,
                            children: [
                              Expanded(flex: 6, child: MainCard),
                              const SizedBox(width: 18),
                              Expanded(flex: 4, child: TabletShortcuts),
                            ],
                          ),
                        ],
                      ),
                    ),
                  )
                else if (IsMedium)
                  Center(
                    child: ConstrainedBox(
                      constraints: const BoxConstraints(maxWidth: 540),
                      child: Column(
                        crossAxisAlignment: CrossAxisAlignment.stretch,
                        children: [
                          if (_Issue != null) ...[
                            _NoticeBanner(Context, Accent),
                            const SizedBox(height: 12),
                          ],
                          MainCard,
                        ],
                      ),
                    ),
                  )
                else ...[
                  if (_Issue != null) ...[
                    _NoticeBanner(Context, Accent),
                    const SizedBox(height: 12),
                  ],
                  MainCard,
                ],
              ],
            ),
          ),
        ],
      ),
    );
  }
}
