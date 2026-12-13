import 'dart:async';
import 'dart:convert';

import 'package:flutter/services.dart';
import 'package:material_ui/material_ui.dart';
import 'package:webview_flutter/webview_flutter.dart';

import 'add_device.dart';
import 'coloros_icons.dart';
import 'coloros_style.dart';
import 'dev_preview_page.dart';
import 'device_identity.dart';
import 'mobile_pairing.dart';
import 'native_bridges.dart';
import 'task_center.dart';
import 'terminal_client.dart';
import 'terminal_projects.dart';

/// 专业级移动端交互终端视图（对标 Termius / Blink Shell / VS Code）：
/// - 支持内嵌到多标签工作台（Embedded: true 时绝不渲染重复 AppBar，单顶栏最大化代码区）
/// - 暗色曜石底色预填充 WebView，彻底消除进入终端时的白屏闪烁
/// - 精简状态条 + 底部专业快捷键坞 + 底部抽屉式终端工具菜单（字号步进/主题/提醒/断开）
class TerminalPage extends StatefulWidget {
  const TerminalPage(
    this.Peer,
    this.Identity,
    this.Resume,
    this.Remember,
    this.Forget, {
    super.key,
    this.Project,
    this.ReadOnlySpectator = false,
    this.TakeoverWriter = false,
    this.Tasks,
    this.Embedded = false,
    this.OnDarkChanged,
  });

  final TerminalProject? Project;
  final PairedDevice Peer;
  final DeviceIdentity Identity;
  final TerminalBookmark? Resume;
  final Future<void> Function(TerminalBookmark) Remember, Forget;
  final bool ReadOnlySpectator;
  final bool TakeoverWriter;
  final TaskCenterController? Tasks;
  final bool Embedded;
  final ValueChanged<bool>? OnDarkChanged;

  @override
  State<TerminalPage> createState() => TerminalPageState();
}

class TerminalPageState extends State<TerminalPage>
    with WidgetsBindingObserver {
  late final WebViewController _Web;
  TerminalClient? _Session;
  late TerminalBookmark? _Bookmark = widget.Resume;
  String _Status = '正在连接主机终端…';
  String _Query = '';
  bool _LocalReady = false,
      _Running = false,
      _Ended = false,
      _Ctrl = false,
      _Searching = false;
  final _Store = MobileStore();
  int _Font = 13, _Columns = 80, _Rows = 24;
  Completer<void>? _Rendered;
  bool _Dark = true;
  late bool _Spectator = widget.ReadOnlySpectator;
  late bool _Takeover = widget.TakeoverWriter;
  bool _WatchTask = false;
  int? _LastExitCode;

  bool get IsDark => _Dark;

  @override
  void initState() {
    super.initState();
    WidgetsBinding.instance.addObserver(this);
    _Web = WebViewController();
    unawaited(_Load());
  }

  Future<void> _Load() async {
    try {
      final PrefRaw = await _Store.Read('preferences');
      if (PrefRaw != null && PrefRaw.isNotEmpty) {
        final Pref = jsonDecode(PrefRaw) as Map<String, dynamic>;
        _Font = (Pref['terminalFont'] as int? ?? 13).clamp(10, 28);
        _Dark = Pref['terminalDark'] as bool? ?? true;
      }
      widget.OnDarkChanged?.call(_Dark);
      await _Web.setBackgroundColor(
        _Dark ? const Color(0xFF0B0F17) : const Color(0xFFFFFFFF),
      );
      await _Web.setJavaScriptMode(JavaScriptMode.unrestricted);
      await _Web.setNavigationDelegate(
        NavigationDelegate(
          onNavigationRequest: (Request) {
            final UriValue = Uri.tryParse(Request.url);
            return UriValue?.scheme == 'file' &&
                    UriValue!.path.endsWith('/assets/terminal/index.html')
                ? NavigationDecision.navigate
                : NavigationDecision.prevent;
          },
        ),
      );
      await _Web.addJavaScriptChannel(
        'TerminalUi',
        onMessageReceived: _Message,
      );
      await _Web.loadFlutterAsset('assets/terminal/index.html');
    } catch (Error) {
      _Report(ConnectionMessage(Error));
    }
  }

  void _Message(JavaScriptMessage Message) {
    if (!mounted) return;
    final Data = jsonDecode(Message.message) as Map<String, dynamic>;
    switch (Data['type']) {
      case 'clipboard':
        if (Data['value'] is String && (Data['value'] as String).isNotEmpty) {
          unawaited(
            Clipboard.setData(ClipboardData(text: Data['value'] as String)),
          );
        }
      case 'ready':
      case 'resize':
        final Size = Data['value'] as List;
        _Columns = (Size[0] as int).clamp(1, 600);
        _Rows = (Size[1] as int).clamp(1, 300);
        _Session?.Resize(_Columns, _Rows);
        if (Data['type'] == 'ready' && !_LocalReady) {
          _LocalReady = true;
          unawaited(_SetAppearance());
          unawaited(_Connect());
        }
      case 'input':
        var Value = Data['value'] as String;
        if (_Ctrl && Value.length == 1) {
          final Code = Value.toUpperCase().codeUnitAt(0);
          if (Code >= 64 && Code <= 95) Value = String.fromCharCode(Code - 64);
          setState(() => _Ctrl = false);
        }
        _Input(Value);
      case 'rendered':
        _Rendered?.complete();
        _Rendered = null;
    }
  }

  Future<void> _SetAppearance() async {
    await _Web.setBackgroundColor(
      _Dark ? const Color(0xFF0B0F17) : const Color(0xFFFFFFFF),
    );
    await _Web.runJavaScript('Appearance($_Font,$_Dark)');
    widget.OnDarkChanged?.call(_Dark);
    unawaited(
      _Store.UpdateMap('preferences', (Fields) {
        Fields['terminalFont'] = _Font;
        Fields['terminalDark'] = _Dark;
      }).catchError((Object _) {}),
    );
  }

  void _Report(String Value) {
    if (mounted) setState(() => _Status = Value);
  }

  void ToggleSearch() {
    if (mounted) setState(() => _Searching = !_Searching);
  }

  Future<void> OpenToolsSheet() async {
    final Active = _Session?.Ready == true;
    final SheetBg = _Dark ? const Color(0xFF141923) : Colors.white;
    final Ink = _Dark ? const Color(0xFFE6EDF3) : const Color(0xFF111827);
    final Muted = _Dark ? const Color(0xFF8B949E) : const Color(0xFF6B7280);
    final Accent = _Dark ? const Color(0xFF38BDF8) : const Color(0xFF007AFF);
    final DividerColor = _Dark
        ? Colors.white.withValues(alpha: 0.08)
        : Colors.black.withValues(alpha: 0.07);

    await showModalBottomSheet<void>(
      context: context,
      backgroundColor: SheetBg,
      showDragHandle: true,
      builder: (Sheet) => StatefulBuilder(
        builder: (Sheet, RefreshSheet) => SafeArea(
          child: Padding(
            padding: const EdgeInsets.fromLTRB(18, 2, 18, 20),
            child: Column(
              mainAxisSize: MainAxisSize.min,
              crossAxisAlignment: CrossAxisAlignment.stretch,
              children: [
                Text(
                  '终端选项',
                  style: TextStyle(
                    fontSize: 17,
                    fontWeight: FontWeight.w700,
                    color: Ink,
                  ),
                ),
                const SizedBox(height: 14),
                // 字号步进控制
                Row(
                  children: [
                    Text(
                      '字体大小',
                      style: TextStyle(
                        fontSize: 14.5,
                        fontWeight: FontWeight.w500,
                        color: Ink,
                      ),
                    ),
                    const Spacer(),
                    _StepChip(
                      Label: 'A-',
                      Dark: _Dark,
                      OnTap: _Font <= 10
                          ? null
                          : () {
                              HapticCue.Detent();
                              setState(() => _Font = (_Font - 1).clamp(10, 28));
                              RefreshSheet(() {});
                              unawaited(_SetAppearance());
                            },
                    ),
                    Padding(
                      padding: const EdgeInsets.symmetric(horizontal: 12),
                      child: Text(
                        '${_Font}px',
                        style: TextStyle(
                          fontSize: 13.5,
                          fontWeight: FontWeight.w600,
                          fontFeatures: const [FontFeature.tabularFigures()],
                          color: Ink,
                        ),
                      ),
                    ),
                    _StepChip(
                      Label: 'A+',
                      Dark: _Dark,
                      OnTap: _Font >= 28
                          ? null
                          : () {
                              HapticCue.Detent();
                              setState(() => _Font = (_Font + 1).clamp(10, 28));
                              RefreshSheet(() {});
                              unawaited(_SetAppearance());
                            },
                    ),
                  ],
                ),
                const SizedBox(height: 12),
                // 深浅色切换
                Row(
                  children: [
                    Text(
                      '终端主题',
                      style: TextStyle(
                        fontSize: 14.5,
                        fontWeight: FontWeight.w500,
                        color: Ink,
                      ),
                    ),
                    const Spacer(),
                    _StepChip(
                      Label: '深色',
                      Selected: _Dark,
                      Dark: _Dark,
                      Accent: Accent,
                      OnTap: () {
                        if (_Dark) return;
                        HapticCue.Detent();
                        setState(() => _Dark = true);
                        RefreshSheet(() {});
                        unawaited(_SetAppearance());
                      },
                    ),
                    const SizedBox(width: 8),
                    _StepChip(
                      Label: '浅色',
                      Selected: !_Dark,
                      Dark: _Dark,
                      Accent: Accent,
                      OnTap: () {
                        if (!_Dark) return;
                        HapticCue.Detent();
                        setState(() => _Dark = false);
                        RefreshSheet(() {});
                        unawaited(_SetAppearance());
                      },
                    ),
                  ],
                ),
                Divider(height: 22, thickness: 0.5, color: DividerColor),
                if (widget.Project?.Commands.isNotEmpty == true)
                  ListTile(
                    dense: true,
                    contentPadding: EdgeInsets.zero,
                    leading: Icon(Icons.code_rounded, color: Accent, size: 20),
                    title: Text(
                      '项目常用命令',
                      style: TextStyle(color: Ink, fontSize: 14.5),
                    ),
                    subtitle: Text(
                      '${widget.Project!.Commands.length} 条预设命令',
                      style: TextStyle(color: Muted, fontSize: 12),
                    ),
                    onTap: Active
                        ? () {
                            Navigator.pop(Sheet);
                            unawaited(_PickProjectCommand());
                          }
                        : null,
                  ),
                ListTile(
                  dense: true,
                  contentPadding: EdgeInsets.zero,
                  leading: Icon(
                    _WatchTask
                        ? Icons.notifications_active_rounded
                        : Icons.notifications_none_rounded,
                    color: _WatchTask ? Accent : Muted,
                    size: 20,
                  ),
                  title: Text(
                    _WatchTask ? '已开启命令完成提醒' : '命令完成提醒',
                    style: TextStyle(color: Ink, fontSize: 14.5),
                  ),
                  subtitle: Text(
                    '耗时构建或脚本结束后推送系统通知',
                    style: TextStyle(color: Muted, fontSize: 12),
                  ),
                  onTap: () {
                    HapticCue.Toggle(!_WatchTask);
                    setState(() => _WatchTask = !_WatchTask);
                    RefreshSheet(() {});
                  },
                ),
                ListTile(
                  dense: true,
                  contentPadding: EdgeInsets.zero,
                  leading: Icon(Icons.preview_outlined, color: Muted, size: 20),
                  title: Text(
                    '受限开发服务预览',
                    style: TextStyle(color: Ink, fontSize: 14.5),
                  ),
                  onTap: () {
                    Navigator.pop(Sheet);
                    Navigator.push(
                      context,
                      ColorOsPageRoute(
                        (_) => DevPreviewPage(
                          widget.Peer,
                          widget.Identity,
                          DefaultLabel: widget.Project?.Name ?? '',
                        ),
                      ),
                    );
                  },
                ),
                if (Active) ...[
                  Divider(height: 16, thickness: 0.5, color: DividerColor),
                  ListTile(
                    dense: true,
                    contentPadding: EdgeInsets.zero,
                    leading: Icon(Icons.pause_circle_outline_rounded,
                        color: Muted, size: 20),
                    title: Text(
                      '分离并保留会话（10 分钟）',
                      style: TextStyle(color: Ink, fontSize: 14.5),
                    ),
                    onTap: () {
                      Navigator.pop(Sheet);
                      _Detach();
                    },
                  ),
                  ListTile(
                    dense: true,
                    contentPadding: EdgeInsets.zero,
                    leading: const Icon(
                      Icons.power_settings_new_rounded,
                      color: Color(0xFFEF4444),
                      size: 20,
                    ),
                    title: const Text(
                      '结束终端进程',
                      style: TextStyle(
                        color: Color(0xFFEF4444),
                        fontSize: 14.5,
                        fontWeight: FontWeight.w600,
                      ),
                    ),
                    onTap: () {
                      Navigator.pop(Sheet);
                      _Session?.End();
                    },
                  ),
                ],
              ],
            ),
          ),
        ),
      ),
    );
  }

  Future<void> _PickProjectCommand() async {
    final Commands = widget.Project?.Commands;
    if (Commands == null || Commands.isEmpty) return;
    final Selected = await showModalBottomSheet<String>(
      context: context,
      showDragHandle: true,
      builder: (Sheet) => SafeArea(
        child: ListView(
          shrinkWrap: true,
          padding: const EdgeInsets.fromLTRB(16, 0, 16, 16),
          children: [
            for (final Entry in Commands.entries)
              ListTile(
                title: Text(Entry.key),
                subtitle: Text(
                  Entry.value,
                  maxLines: 1,
                  overflow: TextOverflow.ellipsis,
                  style: const TextStyle(fontFamily: 'monospace', fontSize: 12),
                ),
                onTap: () => Navigator.pop(Sheet, Entry.value),
              ),
          ],
        ),
      ),
    );
    if (Selected != null && mounted && _Session?.Ready == true) {
      HapticCue.Confirm();
      _Input('${Selected.replaceAll('\r\n', '\n').replaceAll('\n', '\r')}\r');
    }
  }

  Future<void> _Connect() async {
    if (_Running || !_LocalReady || _Ended) return;
    final Session = TerminalClient(widget.Peer, widget.Identity)
      ..Resize(_Columns, _Rows);
    setState(() {
      _Running = true;
      _Session = Session;
      _Status = '正在连接主机…';
    });
    var Reset = true;
    try {
      final Ended = await Session.Run(
        Resume: _Bookmark,
        Directory: widget.Project?.Directory,
        ReadOnlySpectator: _Spectator,
        TakeoverWriter: _Takeover,
        Status: _Report,
        Opened: (Bookmark) async {
          _Bookmark = Bookmark;
          await widget.Remember(Bookmark);
          if (widget.Tasks != null) {
            await widget.Tasks!.Upsert(
              TaskItem(
                Id: 'term-${Bookmark.Token.substring(0, 12)}',
                Kind: TaskKind.Terminal,
                DeviceFingerprint: widget.Peer.Fingerprint,
                DeviceName: widget.Peer.Name,
                Title:
                    '${widget.Project?.Name ?? Bookmark.Shell} (PID ${Bookmark.Pid})',
                Detail: _Spectator ? '只读旁观中' : '交互终端运行中',
                Status: TaskStatus.Running,
                UpdatedAtMs: DateTime.now().millisecondsSinceEpoch,
              ),
            );
          }
        },
        Output: (Bytes, Gap) async {
          if (!mounted) return;
          if (Gap) _Report('较早输出已超出主机缓冲');
          final ExitCode = ParseOsc133ExitCode(Bytes);
          if (ExitCode != null) {
            setState(() => _LastExitCode = ExitCode);
            if (_WatchTask && widget.Tasks != null && _Bookmark != null) {
              _WatchTask = false;
              await widget.Tasks!.Upsert(
                TaskItem(
                  Id: 'term-${_Bookmark!.Token.substring(0, 12)}',
                  Kind: TaskKind.Terminal,
                  DeviceFingerprint: widget.Peer.Fingerprint,
                  DeviceName: widget.Peer.Name,
                  Title: '命令已结束 · ${widget.Project?.Name ?? _Bookmark!.Shell}',
                  Detail: ExitCode == 0 ? '退出码 0（成功）' : '退出码 $ExitCode（异常）',
                  Status: ExitCode == 0
                      ? TaskStatus.Completed
                      : TaskStatus.Failed,
                  UpdatedAtMs: DateTime.now().millisecondsSinceEpoch,
                  Version: DateTime.now().millisecondsSinceEpoch,
                ),
                SendNotification: true,
              );
            }
          }
          final Ack = _Rendered = Completer<void>();
          await _Web.runJavaScript(
            'RenderOutput("${base64.encode(Bytes)}",${Reset || Gap})',
          );
          Reset = false;
          await Ack.future.timeout(const Duration(seconds: 6));
        },
      );
      if (Ended && _Bookmark != null) {
        _Ended = true;
        await widget.Forget(_Bookmark!);
        _Report('会话已结束');
      }
    } catch (Error) {
      if (_Session == Session) _Report(ConnectionMessage(Error));
    } finally {
      Session.Detach();
      if (mounted) setState(() => _Running = false);
    }
  }

  void _Input(String TextValue) {
    try {
      _Session?.Input(TextValue);
    } catch (Error) {
      _Report(ConnectionMessage(Error));
    }
  }

  void _Detach() {
    _Session?.Detach();
    _Session = null;
    _Ctrl = false;
    _Report('已分离保留（10 分钟内可续接）');
    if (_Bookmark != null && widget.Tasks != null) {
      unawaited(
        widget.Tasks!.Upsert(
          TaskItem(
            Id: 'term-${_Bookmark!.Token.substring(0, 12)}',
            Kind: TaskKind.Terminal,
            DeviceFingerprint: widget.Peer.Fingerprint,
            DeviceName: widget.Peer.Name,
            Title:
                '${widget.Project?.Name ?? _Bookmark!.Shell} (PID ${_Bookmark!.Pid})',
            Detail: '已分离保留，点击可原位续接',
            Status: TaskStatus.Detached,
            UpdatedAtMs: DateTime.now().millisecondsSinceEpoch,
            ExpiresAtMs:
                DateTime.now().millisecondsSinceEpoch + 10 * 60 * 1000,
          ),
        ),
      );
    }
  }

  @override
  void didChangeAppLifecycleState(AppLifecycleState State) {
    if (State == AppLifecycleState.paused && _Running) _Detach();
  }

  @override
  void dispose() {
    WidgetsBinding.instance.removeObserver(this);
    _Session?.Detach();
    _Rendered?.complete();
    _Rendered = null;
    if (_LocalReady) {
      unawaited(
        _Web
            .runJavaScript('if (window.DisposeTerminal) DisposeTerminal()')
            .catchError((Object _) {}),
      );
    }
    unawaited(
      _Web.removeJavaScriptChannel('TerminalUi').catchError((Object _) {}),
    );
    super.dispose();
  }

  Future<void> _CopyOrInterrupt() async {
    HapticCue.Confirm();
    final Value = await _Web.runJavaScriptReturningResult(
      'JSON.stringify(Array.from(new TextEncoder().encode(Selection())))',
    );
    dynamic Units = jsonDecode(Value.toString());
    if (Units is String) Units = jsonDecode(Units);
    final Selected = utf8.decode((Units as List).cast<int>());
    if (Selected.isNotEmpty) {
      await Clipboard.setData(ClipboardData(text: Selected));
    } else {
      _Input('\x03');
    }
  }

  Future<void> _PasteClipboard() async {
    final Data = await Clipboard.getData(Clipboard.kTextPlain);
    final Value = Data?.text;
    if (Value != null && Value.isNotEmpty) {
      HapticCue.Confirm();
      _Input(Value.replaceAll('\r\n', '\n').replaceAll('\n', '\r'));
    }
  }

  Widget _KeyCap(
    String Label,
    VoidCallback? OnTap, {
    bool Highlighted = false,
    bool AccentDanger = false,
  }) {
    final Bg = _Dark
        ? (Highlighted
              ? const Color(0xFF2563EB)
              : AccentDanger
              ? const Color(0xFFEF4444).withValues(alpha: 0.16)
              : const Color(0xFF1A2233))
        : (Highlighted
              ? const Color(0xFF007AFF)
              : AccentDanger
              ? const Color(0xFFEF4444).withValues(alpha: 0.12)
              : const Color(0xFFEEF2F7));
    final Fg = Highlighted
        ? Colors.white
        : AccentDanger
        ? (_Dark ? const Color(0xFFFCA5A5) : const Color(0xFFDC2626))
        : (_Dark ? const Color(0xFFE6EDF3) : const Color(0xFF1F2328));
    final BorderColor = _Dark
        ? Colors.white.withValues(alpha: Highlighted ? 0.0 : 0.08)
        : Colors.black.withValues(alpha: Highlighted ? 0.0 : 0.08);
    return Padding(
      padding: const EdgeInsets.only(right: 6),
      child: Material(
        color: Bg,
        shape: RoundedRectangleBorder(
          borderRadius: BorderRadius.circular(8),
          side: BorderSide(color: BorderColor, width: 0.7),
        ),
        child: InkWell(
          borderRadius: BorderRadius.circular(8),
          onTap: OnTap,
          child: ConstrainedBox(
            constraints: const BoxConstraints(minWidth: 38, minHeight: 34),
            child: Padding(
              padding: const EdgeInsets.symmetric(horizontal: 10, vertical: 6),
              child: Center(
                child: Text(
                  Label,
                  style: TextStyle(
                    fontFamily: 'monospace',
                    fontSize: 12.5,
                    fontWeight: FontWeight.w600,
                    fontFeatures: const [FontFeature.tabularFigures()],
                    color: OnTap == null ? Fg.withValues(alpha: 0.35) : Fg,
                  ),
                ),
              ),
            ),
          ),
        ),
      ),
    );
  }

  Widget _BuildWorkspaceBody(BuildContext Context) {
    final Active = _Session?.Ready == true;
    final CanvasBg = _Dark ? const Color(0xFF0B0F17) : const Color(0xFFFFFFFF);
    final ChromeBg = _Dark ? const Color(0xFF111622) : const Color(0xFFF5F7FA);
    final BorderColor = _Dark
        ? Colors.white.withValues(alpha: 0.07)
        : Colors.black.withValues(alpha: 0.08);
    final InkColor = _Dark ? const Color(0xFFE6EDF3) : const Color(0xFF111827);
    final MutedColor = _Dark ? const Color(0xFF8B949E) : const Color(0xFF6B7280);
    final StatusDot = Active
        ? const Color(0xFF22C55E)
        : (_Ended ? const Color(0xFF94A3B8) : const Color(0xFFF59E0B));

    return ColoredBox(
      color: CanvasBg,
      child: Column(
        children: [
          // 极简 28px 实时状态细栏（绿/黄/灰点 + Shell + 退出码 + 按需重连/接管按钮）
          Container(
            height: 30,
            padding: const EdgeInsets.symmetric(horizontal: 12),
            decoration: BoxDecoration(
              color: ChromeBg,
              border: Border(
                bottom: BorderSide(color: BorderColor, width: 0.5),
              ),
            ),
            child: Row(
              children: [
                Container(
                  width: 6.5,
                  height: 6.5,
                  decoration: BoxDecoration(
                    shape: BoxShape.circle,
                    color: StatusDot,
                  ),
                ),
                const SizedBox(width: 7),
                Expanded(
                  child: Text(
                    '$_Status'
                    '${_Bookmark != null ? ' · ${_Bookmark!.Shell}' : ''}'
                    '${_LastExitCode != null ? ' · 退出 $_LastExitCode' : ''}',
                    maxLines: 1,
                    overflow: TextOverflow.ellipsis,
                    style: TextStyle(
                      fontSize: 11.5,
                      color: MutedColor,
                      fontFeatures: const [FontFeature.tabularFigures()],
                    ),
                  ),
                ),
                if (_Spectator && _Running)
                  GestureDetector(
                    onTap: () {
                      HapticCue.Confirm();
                      _Session?.Detach();
                      setState(() {
                        _Spectator = false;
                        _Takeover = true;
                        _Running = false;
                      });
                      unawaited(_Connect());
                    },
                    child: Container(
                      padding: const EdgeInsets.symmetric(
                        horizontal: 8,
                        vertical: 2,
                      ),
                      decoration: BoxDecoration(
                        color: const Color(0xFF2563EB).withValues(alpha: 0.18),
                        borderRadius: BorderRadius.circular(999),
                      ),
                      child: const Text(
                        '接管输入',
                        style: TextStyle(
                          fontSize: 11,
                          fontWeight: FontWeight.w600,
                          color: Color(0xFF60A5FA),
                        ),
                      ),
                    ),
                  )
                else if (!_Running && !_Ended && _LocalReady)
                  GestureDetector(
                    onTap: () {
                      HapticCue.Confirm();
                      unawaited(_Connect());
                    },
                    child: Container(
                      padding: const EdgeInsets.symmetric(
                        horizontal: 8,
                        vertical: 2,
                      ),
                      decoration: BoxDecoration(
                        color: const Color(0xFF2563EB).withValues(alpha: 0.18),
                        borderRadius: BorderRadius.circular(999),
                      ),
                      child: const Text(
                        '重新连接',
                        style: TextStyle(
                          fontSize: 11,
                          fontWeight: FontWeight.w600,
                          color: Color(0xFF60A5FA),
                        ),
                      ),
                    ),
                  ),
              ],
            ),
          ),

          // 可折叠终端输出搜索栏
          if (_Searching)
            Container(
              padding: const EdgeInsets.fromLTRB(12, 6, 8, 6),
              decoration: BoxDecoration(
                color: ChromeBg,
                border: Border(
                  bottom: BorderSide(color: BorderColor, width: 0.5),
                ),
              ),
              child: Row(
                children: [
                  Expanded(
                    child: TextField(
                      autofocus: true,
                      style: TextStyle(fontSize: 13, color: InkColor),
                      onChanged: (Value) => _Query = Value,
                      onSubmitted: (_) => _Web.runJavaScript(
                        'FindText(${jsonEncode(_Query)},false)',
                      ),
                      decoration: InputDecoration(
                        isDense: true,
                        hintText: '搜索终端输出…',
                        hintStyle: TextStyle(color: MutedColor, fontSize: 13),
                        contentPadding: const EdgeInsets.symmetric(
                          horizontal: 10,
                          vertical: 7,
                        ),
                        filled: true,
                        fillColor: CanvasBg,
                        border: OutlineInputBorder(
                          borderRadius: BorderRadius.circular(8),
                          borderSide: BorderSide(
                            color: BorderColor,
                            width: 0.75,
                          ),
                        ),
                        enabledBorder: OutlineInputBorder(
                          borderRadius: BorderRadius.circular(8),
                          borderSide: BorderSide(
                            color: BorderColor,
                            width: 0.75,
                          ),
                        ),
                      ),
                    ),
                  ),
                  for (final Back in [true, false])
                    IconButton(
                      visualDensity: VisualDensity.compact,
                      tooltip: Back ? '上一处' : '下一处',
                      color: InkColor,
                      onPressed: () => _Web.runJavaScript(
                        'FindText(${jsonEncode(_Query)},$Back)',
                      ),
                      icon: Icon(
                        Back
                            ? Icons.keyboard_arrow_up_rounded
                            : Icons.keyboard_arrow_down_rounded,
                        size: 20,
                      ),
                    ),
                  IconButton(
                    visualDensity: VisualDensity.compact,
                    tooltip: '关闭搜索',
                    color: MutedColor,
                    onPressed: () => setState(() => _Searching = false),
                    icon: const Icon(Icons.close_rounded, size: 18),
                  ),
                ],
              ),
            ),

          // 终端主画布
          Expanded(
            child: Stack(
              fit: StackFit.expand,
              children: [
                WebViewWidget(controller: _Web),
                if (!_LocalReady)
                  ColoredBox(
                    color: CanvasBg,
                    child: Center(
                      child: Row(
                        mainAxisSize: MainAxisSize.min,
                        children: [
                          SizedBox(
                            width: 14,
                            height: 14,
                            child: CircularProgressIndicator(
                              strokeWidth: 1.8,
                              color: MutedColor,
                            ),
                          ),
                          const SizedBox(width: 10),
                          Text(
                            _Status,
                            style: TextStyle(fontSize: 13, color: MutedColor),
                          ),
                        ],
                      ),
                    ),
                  ),
              ],
            ),
          ),

          // 专业移动端快捷键坞（Termius 风格：修饰键 + 导航 + 高频符号 + 粘贴/中断 + 键盘收起）
          SafeArea(
            top: false,
            child: Container(
              decoration: BoxDecoration(
                color: ChromeBg,
                border: Border(
                  top: BorderSide(color: BorderColor, width: 0.5),
                ),
              ),
              padding: const EdgeInsets.fromLTRB(10, 6, 6, 6),
              child: Row(
                children: [
                  Expanded(
                    child: SingleChildScrollView(
                      scrollDirection: Axis.horizontal,
                      child: Row(
                        children: [
                          _KeyCap(
                            _Ctrl ? 'Ctrl ●' : 'Ctrl',
                            Active
                                ? () {
                                    HapticCue.Detent();
                                    setState(() => _Ctrl = !_Ctrl);
                                  }
                                : null,
                            Highlighted: _Ctrl,
                          ),
                          for (final Key in const {
                            'Esc': '\x1b',
                            'Tab': '\t',
                            '↑': '\x1b[A',
                            '↓': '\x1b[B',
                            '←': '\x1b[D',
                            '→': '\x1b[C',
                            '/': '/',
                            '-': '-',
                            '~': '~',
                            '|': '|',
                          }.entries)
                            _KeyCap(
                              Key.key,
                              Active ? () => _Input(Key.value) : null,
                            ),
                          _KeyCap('粘贴', Active ? _PasteClipboard : null),
                          _KeyCap(
                            'Ctrl+C',
                            Active ? _CopyOrInterrupt : null,
                            AccentDanger: true,
                          ),
                        ],
                      ),
                    ),
                  ),
                  IconButton(
                    visualDensity: VisualDensity.compact,
                    tooltip: '收起键盘',
                    color: MutedColor,
                    onPressed: () =>
                        FocusManager.instance.primaryFocus?.unfocus(),
                    icon: const Icon(
                      Icons.keyboard_hide_rounded,
                      size: 19,
                    ),
                  ),
                ],
              ),
            ),
          ),
        ],
      ),
    );
  }

  @override
  Widget build(BuildContext Context) {
    if (widget.Embedded) {
      return _BuildWorkspaceBody(Context);
    }
    final CanvasBg = _Dark ? const Color(0xFF0B0F17) : const Color(0xFFFFFFFF);
    final ChromeBg = _Dark ? const Color(0xFF111622) : const Color(0xFFF5F7FA);
    final InkColor = _Dark ? const Color(0xFFE6EDF3) : const Color(0xFF111827);
    return Scaffold(
      backgroundColor: CanvasBg,
      appBar: AppBar(
        backgroundColor: ChromeBg,
        foregroundColor: InkColor,
        surfaceTintColor: Colors.transparent,
        scrolledUnderElevation: 0,
        leading: IconButton(
          tooltip: '返回',
          icon: ColorOsIcon(ColorOsGlyph.Back, ColorValue: InkColor, Size: 18),
          onPressed: () => Navigator.maybePop(Context),
        ),
        title: Text(
          widget.Project?.Name ?? widget.Peer.Name,
          style: TextStyle(
            fontSize: 15.5,
            fontWeight: FontWeight.w600,
            color: InkColor,
          ),
        ),
        actions: [
          IconButton(
            tooltip: '搜索输出',
            icon: const Icon(Icons.search_rounded, size: 20),
            onPressed: ToggleSearch,
          ),
          IconButton(
            tooltip: '终端选项',
            icon: const Icon(Icons.more_horiz_rounded, size: 21),
            onPressed: OpenToolsSheet,
          ),
        ],
      ),
      body: _BuildWorkspaceBody(Context),
    );
  }
}

class _StepChip extends StatelessWidget {
  const _StepChip({
    required this.Label,
    required this.Dark,
    this.Selected = false,
    this.Accent,
    required this.OnTap,
  });

  final String Label;
  final bool Dark;
  final bool Selected;
  final Color? Accent;
  final VoidCallback? OnTap;

  @override
  Widget build(BuildContext Context) {
    final ActiveColor = Accent ?? const Color(0xFF007AFF);
    final Bg = Selected
        ? ActiveColor.withValues(alpha: Dark ? 0.24 : 0.14)
        : (Dark
              ? Colors.white.withValues(alpha: 0.08)
              : Colors.black.withValues(alpha: 0.06));
    final Fg = Selected
        ? ActiveColor
        : (Dark ? const Color(0xFFE6EDF3) : const Color(0xFF111827));
    return Material(
      color: Bg,
      borderRadius: BorderRadius.circular(10),
      child: InkWell(
        borderRadius: BorderRadius.circular(10),
        onTap: OnTap,
        child: Padding(
          padding: const EdgeInsets.symmetric(horizontal: 14, vertical: 7),
          child: Text(
            Label,
            style: TextStyle(
              fontSize: 13,
              fontWeight: FontWeight.w600,
              color: OnTap == null ? Fg.withValues(alpha: 0.35) : Fg,
            ),
          ),
        ),
      ),
    );
  }
}
