part of 'device_detail_page.dart';

extension _DeviceInformation on _DeviceDetailPageState {
  List<Widget> _InfoCards(bool Dark) {
    final Ink = ColorOsPalette.Ink(Dark);
    final Muted = ColorOsPalette.Muted(Dark);
    final Accent = ColorOsPalette.Accent(Dark);
    final Peer = widget.Peer;
    final Line = Divider(
      height: 0.5,
      thickness: 0.5,
      indent: 16,
      color: ColorOsPalette.Hairline(Dark),
    );

    Widget Card(List<Widget> Items) => LuminousGlassCard(
      Radius: 22,
      Padding: EdgeInsets.zero,
      Margin: EdgeInsets.zero,
      Child: Column(children: Items),
    );

    Widget Field(String Name, String Value, {bool Spec = false}) {
      final Label = Text(
        Name,
        style: TextStyle(fontSize: Spec ? 13.5 : 14.5, color: Ink),
      );
      return Padding(
        padding: EdgeInsets.symmetric(horizontal: 16, vertical: Spec ? 12 : 14),
        child: Row(
          crossAxisAlignment: Spec
              ? CrossAxisAlignment.start
              : CrossAxisAlignment.center,
          children: [
            Spec ? SizedBox(width: 68, child: Label) : Label,
            const SizedBox(width: 12),
            Expanded(
              child: Text(
                Value,
                textAlign: TextAlign.right,
                maxLines: Spec ? 2 : 1,
                overflow: TextOverflow.ellipsis,
                style: TextStyle(
                  fontSize: Spec ? 13 : 13.5,
                  height: Spec ? 1.35 : null,
                  color: Muted,
                  fontFeatures: const [FontFeature.tabularFigures()],
                ),
              ),
            ),
          ],
        ),
      );
    }

    Widget Details() {
      final Values = [
        if (_Specs case final Specs?) ...[
          ('系统版本', Specs.Os),
          ('处理器', Specs.Cpu),
          ('显卡', Specs.Gpu),
          ('内存', Specs.Ram),
          ('主板', Specs.Board),
          ('网卡', Specs.Nic),
        ],
      ].where((Entry) => Entry.$2.isNotEmpty);
      final Notes = [
        _Labels.Project,
        _Labels.Location,
        _Labels.Owner,
      ].where((Part) => Part.isNotEmpty).join(' · ');
      final Id = Peer.Fingerprint;
      const Insets = EdgeInsets.symmetric(horizontal: 16, vertical: 13);
      return Column(
        children: [
          if (Values.isEmpty) ...[
            Line,
            Padding(
              padding: Insets,
              child: Row(
                children: [
                  Expanded(
                    child: Text(
                      _Online ? '暂未读取到硬件信息' : '设备在线后自动同步硬件规格',
                      style: TextStyle(fontSize: 13, color: Muted),
                    ),
                  ),
                  if (widget.OnRefreshSpecs != null && _Online)
                    TextButton(
                      onPressed: () => _RefreshSpecs(),
                      child: const Text('刷新'),
                    ),
                ],
              ),
            ),
          ] else
            for (final (Name, Value) in Values) ...[
              Line,
              Field(Name, Value, Spec: true),
            ],
          Line,
          InkWell(
            onTap: _CopyFingerprint,
            child: Padding(
              padding: Insets,
              child: Row(
                children: [
                  Text('设备指纹', style: TextStyle(fontSize: 14, color: Ink)),
                  const Spacer(),
                  Text(
                    Id.length > 10 ? '${Id.substring(0, 10)}…' : Id,
                    style: TextStyle(
                      fontFamily: 'monospace',
                      fontSize: 12.5,
                      color: Muted,
                    ),
                  ),
                  const SizedBox(width: 8),
                  Text(
                    _Copied ? '已复制' : '复制',
                    style: TextStyle(
                      fontSize: 12.5,
                      fontWeight: FontWeight.w600,
                      color: _Copied ? ColorOsPalette.AccentMint(Dark) : Accent,
                    ),
                  ),
                ],
              ),
            ),
          ),
          if (Notes.isNotEmpty) ...[Line, Field('备注分组', Notes)],
        ],
      );
    }

    return [
      Card([
        Field('连接地址', Peer.Address),
        Line,
        Field('连接方式', Peer.Relay != null ? '局域网直连 · 可中继' : '局域网免中继直连'),
      ]),
      const SizedBox(height: 12),
      Card([
        InkWell(
          borderRadius: BorderRadius.circular(22),
          onTap: _ToggleDetails,
          child: Padding(
            padding: const EdgeInsets.symmetric(horizontal: 16, vertical: 14),
            child: Row(
              children: [
                Text(
                  '更多设备信息',
                  style: TextStyle(
                    fontSize: 14.5,
                    fontWeight: FontWeight.w500,
                    color: Ink,
                  ),
                ),
                const Spacer(),
                if (_LoadingSpecs)
                  SizedBox(
                    width: 13,
                    height: 13,
                    child: CircularProgressIndicator(
                      strokeWidth: 1.8,
                      color: Accent,
                    ),
                  )
                else
                  Text(
                    _DetailsExpanded ? '收起' : '硬件与指纹',
                    style: TextStyle(fontSize: 12.5, color: Muted),
                  ),
                const SizedBox(width: 6),
                AnimatedRotation(
                  turns: _DetailsExpanded ? 0.25 : 0.0,
                  duration: const Duration(milliseconds: 200),
                  curve: Curves.easeOutCubic,
                  child: ColorOsIcon(
                    ColorOsGlyph.ChevronRight,
                    ColorValue: Muted,
                    Size: 15,
                    Filled: false,
                  ),
                ),
              ],
            ),
          ),
        ),
        AnimatedSize(
          duration: const Duration(milliseconds: 220),
          curve: Curves.easeOutCubic,
          alignment: Alignment.topCenter,
          child: _DetailsExpanded ? Details() : const SizedBox.shrink(),
        ),
      ]),
    ];
  }
}
