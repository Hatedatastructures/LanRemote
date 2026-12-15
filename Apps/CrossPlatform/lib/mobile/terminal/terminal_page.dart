import 'dart:async';
import 'dart:convert';

import 'package:flutter/services.dart';
import 'package:material_ui/material_ui.dart';
import 'package:webview_flutter/webview_flutter.dart';

import '../add_device.dart';
import '../coloros_icons.dart';
import '../coloros_style.dart';
import '../dev_preview_page.dart';
import '../device_identity.dart';
import '../mobile_pairing.dart';
import '../native_bridges.dart';
import '../task_center.dart';
import '../terminal_client.dart';
import '../terminal_projects.dart';

part 'terminal_sheets.dart';
part 'terminal_toolbar.dart';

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
    this.OnConnected,
    this.Tasks,
    this.Embedded = false,
    this.OnDarkChanged,
  });

  final TerminalProject? Project;
  final VoidCallback? OnConnected;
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

  void _SetState(VoidCallback Fn) {
    if (mounted) setState(Fn);
  }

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

  Future<void> OpenToolsSheet() => _ShowToolsSheetImpl();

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
          if (!mounted) return;
          widget.OnConnected?.call();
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
            ExpiresAtMs: DateTime.now().millisecondsSinceEpoch + 10 * 60 * 1000,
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
        _Web.runJavaScript(
          'if (window.DisposeTerminal) DisposeTerminal()',
        ).catchError((Object _) {}),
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
