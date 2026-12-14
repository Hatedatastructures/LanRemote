part of 'device_detail_page.dart';

class _DeviceConnectionCard extends StatelessWidget {
  const _DeviceConnectionCard({
    required this.Peer,
    required this.Ink,
    required this.Muted,
    required this.Hairline,
  });

  final PairedDevice Peer;
  final Color Ink;
  final Color Muted;
  final Color Hairline;

  @override
  Widget build(BuildContext Context) => LuminousGlassCard(
    Radius: 22,
    Padding: EdgeInsets.zero,
    Margin: EdgeInsets.zero,
    Child: Column(
      children: [
        _InfoLine(
          Label: '连接地址',
          Value: Peer.Address,
          Ink: Ink,
          Muted: Muted,
        ),
        Divider(
          height: 0.5,
          thickness: 0.5,
          indent: 16,
          color: Hairline,
        ),
        _InfoLine(
          Label: '连接方式',
          Value: Peer.Relay != null ? '局域网直连 · 可中继' : '局域网免中继直连',
          Ink: Ink,
          Muted: Muted,
        ),
      ],
    ),
  );
}

class _DeviceSpecsSection extends StatelessWidget {
  const _DeviceSpecsSection({
    required this.Peer,
    required this.Online,
    required this.DetailsExpanded,
    required this.LoadingSpecs,
    required this.Copied,
    required this.SpecRows,
    required this.NoteParts,
    required this.Ink,
    required this.Muted,
    required this.Accent,
    required this.Green,
    required this.Hairline,
    required this.OnToggleExpand,
    required this.OnRefreshSpecs,
    required this.OnCopyFingerprint,
  });

  final PairedDevice Peer;
  final bool Online;
  final bool DetailsExpanded;
  final bool LoadingSpecs;
  final bool Copied;
  final List<(String, String)> SpecRows;
  final List<String> NoteParts;
  final Color Ink;
  final Color Muted;
  final Color Accent;
  final Color Green;
  final Color Hairline;
  final VoidCallback OnToggleExpand;
  final VoidCallback? OnRefreshSpecs;
  final VoidCallback OnCopyFingerprint;

  @override
  Widget build(BuildContext Context) => LuminousGlassCard(
    Radius: 22,
    Padding: EdgeInsets.zero,
    Margin: EdgeInsets.zero,
    Child: Column(
      children: [
        InkWell(
          borderRadius: BorderRadius.circular(22),
          onTap: OnToggleExpand,
          child: Padding(
            padding: const EdgeInsets.symmetric(
              horizontal: 16,
              vertical: 14,
            ),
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
                if (LoadingSpecs)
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
                    DetailsExpanded ? '收起' : '硬件与指纹',
                    style: TextStyle(fontSize: 12.5, color: Muted),
                  ),
                const SizedBox(width: 6),
                AnimatedRotation(
                  turns: DetailsExpanded ? 0.25 : 0.0,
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
          child: !DetailsExpanded
              ? const SizedBox.shrink()
              : Column(
                  children: [
                    Divider(
                      height: 0.5,
                      thickness: 0.5,
                      indent: 16,
                      color: Hairline,
                    ),
                    if (SpecRows.isNotEmpty)
                      for (var I = 0; I < SpecRows.length; ++I) ...[
                        if (I > 0)
                          Divider(
                            height: 0.5,
                            thickness: 0.5,
                            indent: 16,
                            color: Hairline,
                          ),
                        _SpecLine(
                          Label: SpecRows[I].$1,
                          Value: SpecRows[I].$2,
                          Ink: Ink,
                          Muted: Muted,
                        ),
                      ]
                    else
                      Padding(
                        padding: const EdgeInsets.symmetric(
                          horizontal: 16,
                          vertical: 13,
                        ),
                        child: Row(
                          children: [
                            Expanded(
                              child: Text(
                                Online
                                    ? '暂未读取到硬件信息'
                                    : '设备在线后自动同步硬件规格',
                                style: TextStyle(
                                  fontSize: 13,
                                  color: Muted,
                                ),
                              ),
                            ),
                            if (OnRefreshSpecs != null && Online)
                              TextButton(
                                onPressed: OnRefreshSpecs,
                                child: const Text('刷新'),
                              ),
                          ],
                        ),
                      ),
                    Divider(
                      height: 0.5,
                      thickness: 0.5,
                      indent: 16,
                      color: Hairline,
                    ),
                    InkWell(
                      onTap: OnCopyFingerprint,
                      child: Padding(
                        padding: const EdgeInsets.symmetric(
                          horizontal: 16,
                          vertical: 13,
                        ),
                        child: Row(
                          children: [
                            Text(
                              '设备指纹',
                              style: TextStyle(
                                fontSize: 14,
                                color: Ink,
                              ),
                            ),
                            const Spacer(),
                            Text(
                              '${Peer.Fingerprint.substring(0, 10)}…',
                              style: TextStyle(
                                fontFamily: 'monospace',
                                fontSize: 12.5,
                                color: Muted,
                              ),
                            ),
                            const SizedBox(width: 8),
                            Text(
                              Copied ? '已复制' : '复制',
                              style: TextStyle(
                                fontSize: 12.5,
                                fontWeight: FontWeight.w600,
                                color: Copied ? Green : Accent,
                              ),
                            ),
                          ],
                        ),
                      ),
                    ),
                    if (NoteParts.isNotEmpty) ...[
                      Divider(
                        height: 0.5,
                        thickness: 0.5,
                        indent: 16,
                        color: Hairline,
                      ),
                      _InfoLine(
                        Label: '备注分组',
                        Value: NoteParts.join(' · '),
                        Ink: Ink,
                        Muted: Muted,
                      ),
                    ],
                  ],
                ),
        ),
      ],
    ),
  );
}

class _SpecLine extends StatelessWidget {
  const _SpecLine({
    required this.Label,
    required this.Value,
    required this.Ink,
    required this.Muted,
  });

  final String Label;
  final String Value;
  final Color Ink;
  final Color Muted;

  @override
  Widget build(BuildContext Context) => Padding(
    padding: const EdgeInsets.symmetric(horizontal: 16, vertical: 12),
    child: Row(
      crossAxisAlignment: CrossAxisAlignment.start,
      children: [
        SizedBox(
          width: 68,
          child: Text(Label, style: TextStyle(fontSize: 13.5, color: Ink)),
        ),
        const SizedBox(width: 12),
        Expanded(
          child: Text(
            Value,
            textAlign: TextAlign.right,
            maxLines: 2,
            overflow: TextOverflow.ellipsis,
            style: TextStyle(
              fontSize: 13,
              height: 1.35,
              color: Muted,
              fontFeatures: const [FontFeature.tabularFigures()],
            ),
          ),
        ),
      ],
    ),
  );
}

class _InfoLine extends StatelessWidget {
  const _InfoLine({
    required this.Label,
    required this.Value,
    required this.Ink,
    required this.Muted,
  });

  final String Label;
  final String Value;
  final Color Ink;
  final Color Muted;

  @override
  Widget build(BuildContext Context) => Padding(
    padding: const EdgeInsets.symmetric(horizontal: 16, vertical: 14),
    child: Row(
      children: [
        Text(Label, style: TextStyle(fontSize: 14.5, color: Ink)),
        const SizedBox(width: 12),
        Expanded(
          child: Text(
            Value,
            textAlign: TextAlign.right,
            maxLines: 1,
            overflow: TextOverflow.ellipsis,
            style: TextStyle(
              fontSize: 13.5,
              color: Muted,
              fontFeatures: const [FontFeature.tabularFigures()],
            ),
          ),
        ),
      ],
    ),
  );
}
