import 'dart:async';
import 'dart:convert';

import 'package:flutter/services.dart';
import 'package:material_ui/material_ui.dart';

import '../coloros_icons.dart';
import '../coloros_style.dart';
import '../dev_preview_page.dart';
import '../device_identity.dart';
import '../mobile_pairing.dart';
import '../native_bridges.dart';
import '../task_center.dart';
import '../terminal_client.dart';
import '../terminal_projects.dart';
import 'terminal_page.dart';

part 'terminal_session_list.dart';
part 'terminal_workspace_bar.dart';

class _OpenTerminalTab {
  _OpenTerminalTab({
    required this.KeyId,
    required this.Label,
    this.Bookmark,
    this.Project,
    this.ReadOnlySpectator = false,
    this.TakeoverWriter = false,
  }) : StateKey = GlobalKey<TerminalPageState>();

  final int KeyId;
  final String Label;
  final TerminalBookmark? Bookmark;
  final TerminalProject? Project;
  final bool ReadOnlySpectator;
  final bool TakeoverWriter;
  final GlobalKey<TerminalPageState> StateKey;
}

/// ColorOS 17 × Termius 风格移动端终端工作台：
/// - 目录页：ColorOS 17 天光底布 + 暗色终端启动英雄卡 + 在线会话/项目/可续接分组卡片
/// - 终端页：单顶栏全屏沉浸工作区（绝无双层 AppBar 堆叠），集约化标签切换 + 搜索 + 抽屉选项
class TerminalsPage extends StatefulWidget {
  const TerminalsPage(
    this.Peer,
    this.Identity, {
    super.key,
    this.OnConnected,
    this.Tasks,
  });

  final VoidCallback? OnConnected;
  final PairedDevice Peer;
  final DeviceIdentity Identity;
  final TaskCenterController? Tasks;

  @override
  State<TerminalsPage> createState() => _TerminalsPageState();
}

class _TerminalsPageState extends State<TerminalsPage> {
  final _Store = MobileStore();
  Map<String, dynamic>? _Saved;
  List<HostTerminalEntry> _HostDirectory = const [];
  final _OpenTabs = <_OpenTerminalTab>[];
  int _ActiveTab = -1; // -1 表示显示终端目录与项目启动页
  int _TabSeq = 0;
  bool _LoadingHost = false;
  bool _TerminalDark = true;
  String? _Issue;

  void _SetState(VoidCallback Fn) {
    if (mounted) setState(Fn);
  }

  @override
  void initState() {
    super.initState();
    unawaited(_Load());
    if (widget.Identity.Certificate != 'fixture') {
      unawaited(_RefreshHostDirectory());
    }
  }

  List<TerminalBookmark> get _Items =>
      ((_Saved?[widget.Peer.Fingerprint] as List?) ?? [])
          .cast<Map<String, dynamic>>()
          .map(TerminalBookmark.FromJson)
          .toList();

  Future<void> _Load() async {
    try {
      final TextValue = await _Store.Read('terminals');
      final Saved = TextValue == null
          ? <String, dynamic>{}
          : jsonDecode(TextValue) as Map<String, dynamic>;
      final Rows = (Saved[widget.Peer.Fingerprint] as List?) ?? [];
      for (final Row in Rows) {
        TerminalBookmark.FromJson(Row as Map<String, dynamic>);
      }
      if (mounted) {
        setState(() {
          _Saved = Saved;
          _Issue = null;
        });
      }
    } catch (_) {
      if (mounted) setState(() => _Issue = '无法读取安全存储中的终端记录。');
    }
  }

  Future<void> _RefreshHostDirectory() async {
    if (_LoadingHost) return;
    setState(() => _LoadingHost = true);
    try {
      final List = await FetchHostTerminals(widget.Peer, widget.Identity);
      if (mounted) setState(() => _HostDirectory = List);
    } catch (_) {
    } finally {
      if (mounted) setState(() => _LoadingHost = false);
    }
  }

  Future<void> _Update(TerminalBookmark Item, bool Keep) async {
    final Current = _Saved ?? <String, dynamic>{};
    final Next = {
      ...Current,
      widget.Peer.Fingerprint: [
        if (Keep) Item.ToJson(),
        for (final Other in _Items)
          if (Item.Token != Other.Token) Other.ToJson(),
      ],
    };
    await _Store.Write('terminals', jsonEncode(Next));
    if (mounted) setState(() => _Saved = Next);
  }

  void _OpenInTab({
    TerminalBookmark? Resume,
    TerminalProject? Project,
    bool ReadOnlySpectator = false,
    bool TakeoverWriter = false,
    String? CustomLabel,
  }) {
    HapticCue.Confirm();
    final Id = ++_TabSeq;
    final Label =
        CustomLabel ??
        Project?.Name ??
        (Resume != null ? '${Resume.Shell} #${Resume.Pid}' : '终端 $Id');
    setState(() {
      _OpenTabs.add(
        _OpenTerminalTab(
          KeyId: Id,
          Label: ReadOnlySpectator ? '$Label · 旁观' : Label,
          Bookmark: Resume,
          Project: Project,
          ReadOnlySpectator: ReadOnlySpectator,
          TakeoverWriter: TakeoverWriter,
        ),
      );
      _ActiveTab = _OpenTabs.length - 1;
    });
  }

  void _CloseTab(int Index) {
    if (Index < 0 || Index >= _OpenTabs.length) return;
    HapticCue.Detent();
    setState(() {
      _OpenTabs.removeAt(Index);
      if (_ActiveTab >= _OpenTabs.length) {
        _ActiveTab = _OpenTabs.length - 1;
      }
    });
  }

  TerminalPageState? get _CurrentTerminalState =>
      (_ActiveTab >= 0 && _ActiveTab < _OpenTabs.length)
      ? _OpenTabs[_ActiveTab].StateKey.currentState
      : null;

  @override
  Widget build(BuildContext Context) {
    final InTerminal = _ActiveTab >= 0 && _ActiveTab < _OpenTabs.length;
    final Dark = InTerminal
        ? _TerminalDark
        : Theme.of(Context).brightness == Brightness.dark;

    return PopScope(
      canPop: !InTerminal,
      onPopInvokedWithResult: (DidPop, _) {
        if (!DidPop && InTerminal) {
          setState(() => _ActiveTab = -1);
        }
      },
      child: AnnotatedRegion<SystemUiOverlayStyle>(
        value: Dark ? SystemUiOverlayStyle.light : SystemUiOverlayStyle.dark,
        child: InTerminal
            ? _BuildTerminalWorkspace(Context)
            : _BuildHubScaffold(Context),
      ),
    );
  }
}
