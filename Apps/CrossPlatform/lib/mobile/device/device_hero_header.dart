part of 'device_detail_page.dart';

class _DeviceHeroHeader extends StatelessWidget {
  const _DeviceHeroHeader({
    required this.PeerName,
    required this.HeroSubtitle,
    required this.Online,
    required this.Dark,
    required this.Thumbnail,
    required this.OnTapPreview,
  });

  final String PeerName;
  final String HeroSubtitle;
  final bool Online;
  final bool Dark;
  final Uint8List? Thumbnail;
  final VoidCallback OnTapPreview;

  @override
  Widget build(BuildContext Context) => GestureDetector(
    onTap: OnTapPreview,
    child: AspectRatio(
      aspectRatio: 16 / 9.5,
      child: Stack(
        fit: StackFit.expand,
        children: [
          const ColoredBox(color: Color(0xFF0F172A)),
          if (Thumbnail != null)
            Image.memory(
              Thumbnail!,
              fit: BoxFit.cover,
              width: double.infinity,
              height: double.infinity,
              gaplessPlayback: true,
            )
          else
            DecoratedBox(
              decoration: BoxDecoration(
                gradient: LinearGradient(
                  begin: Alignment.topLeft,
                  end: Alignment.bottomRight,
                  colors: Online
                      ? (Dark
                            ? const [
                                Color(0xFF172554),
                                Color(0xFF0369A1),
                              ]
                            : const [
                                Color(0xFF93C5FD),
                                Color(0xFF2563EB),
                              ])
                      : (Dark
                            ? const [
                                Color(0xFF1E293B),
                                Color(0xFF334155),
                              ]
                            : const [
                                Color(0xFFE2E8F0),
                                Color(0xFFCBD5E1),
                              ]),
                ),
              ),
              child: Center(
                child: Icon(
                  Icons.desktop_windows_rounded,
                  color: Colors.white.withValues(alpha: 0.72),
                  size: 46,
                ),
              ),
            ),
          // 底部克制渐变暗罩，确保设备名在任意亮色/暗色壁纸上清晰可读
          const DecoratedBox(
            decoration: BoxDecoration(
              gradient: LinearGradient(
                begin: Alignment.topCenter,
                end: Alignment.bottomCenter,
                stops: [0.0, 0.42, 1.0],
                colors: [
                  Color(0x1F000000),
                  Color(0x00000000),
                  Color(0xBF0B1220),
                ],
              ),
            ),
          ),
          // 左上角极简在线状态胶囊
          Positioned(
            left: 14,
            top: 14,
            child: Container(
              padding: const EdgeInsets.symmetric(
                horizontal: 10,
                vertical: 4,
              ),
              decoration: BoxDecoration(
                color: Colors.black.withValues(alpha: 0.44),
                borderRadius: BorderRadius.circular(999),
                border: Border.all(
                  color: Colors.white.withValues(alpha: 0.16),
                  width: 0.6,
                ),
              ),
              child: Row(
                mainAxisSize: MainAxisSize.min,
                children: [
                  Container(
                    width: 6.5,
                    height: 6.5,
                    decoration: BoxDecoration(
                      shape: BoxShape.circle,
                      color: Online
                          ? const Color(0xFF22C55E)
                          : const Color(0xFF94A3B8),
                    ),
                  ),
                  const SizedBox(width: 5),
                  Text(
                    Online ? '在线' : '离线',
                    style: const TextStyle(
                      fontSize: 11.5,
                      fontWeight: FontWeight.w600,
                      color: Colors.white,
                    ),
                  ),
                ],
              ),
            ),
          ),
          // 左下角设备名与精简系统副标题
          Positioned(
            left: 16,
            right: 16,
            bottom: 14,
            child: Column(
              crossAxisAlignment: CrossAxisAlignment.start,
              mainAxisSize: MainAxisSize.min,
              children: [
                Text(
                  PeerName,
                  maxLines: 1,
                  overflow: TextOverflow.ellipsis,
                  style: const TextStyle(
                    fontSize: 22,
                    fontWeight: FontWeight.w700,
                    color: Colors.white,
                    letterSpacing: -0.3,
                  ),
                ),
                const SizedBox(height: 3),
                Text(
                  HeroSubtitle,
                  maxLines: 1,
                  overflow: TextOverflow.ellipsis,
                  style: TextStyle(
                    fontSize: 12.5,
                    color: Colors.white.withValues(alpha: 0.82),
                  ),
                ),
              ],
            ),
          ),
        ],
      ),
    ),
  );
}
