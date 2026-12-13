import 'dart:convert';
import 'package:material_ui/material_ui.dart';

import 'coloros_icons.dart';
import 'coloros_style.dart';
import 'device_identity.dart';
import 'lan_link.dart';

class TerminalProject {
  const TerminalProject(this.Name, this.Directory, this.Commands);
  final String Name, Directory;
  final Map<String, String> Commands;

  Map<String, dynamic> ToJson() => {
    'name': Name,
    'directory': Directory,
    'commands': Commands,
  };
  static TerminalProject FromJson(Map<String, dynamic> Data) {
    final Name = (Data['name'] as String).trim(),
        Path = (Data['directory'] as String).trim();
    final Commands = Map<String, String>.from(Data['commands'] as Map);
    if (Name.isEmpty ||
        Name.length > 80 ||
        (!RegExp(r'^[A-Za-z]:[\\/]').hasMatch(Path) && !Path.startsWith('/')) ||
        utf8.encode(Path).length > 1024 ||
        Path.contains(RegExp(r'[\x00-\x1f]')) ||
        Commands.length > 16 ||
        Commands.entries.any(
          (E) =>
              E.key.trim().isEmpty ||
              E.key.length > 80 ||
              E.value.trim().isEmpty ||
              utf8.encode(E.value).length > 4096,
        )) {
      throw const MobileIssue('请填写项目名、主机绝对目录和完整的命令名称及内容。');
    }
    return TerminalProject(Name, Path, Commands);
  }
}

class ProjectShelf extends StatefulWidget {
  const ProjectShelf(this.Fingerprint, this.Open, {super.key});
  final String Fingerprint;
  final ValueChanged<TerminalProject> Open;
  @override
  State<ProjectShelf> createState() => _ProjectShelfState();
}

class _ProjectShelfState extends State<ProjectShelf> {
  final _Store = MobileStore();
  Map<String, dynamic>? _All;
  List<TerminalProject> _Rows = [];
  String? _Issue;

  @override
  void initState() {
    super.initState();
    _Load();
  }

  Future<void> _Load() async {
    try {
      final Raw = await _Store.Read('projects');
      final All = Raw == null
          ? <String, dynamic>{}
          : jsonDecode(Raw) as Map<String, dynamic>;
      final Rows = ((All[widget.Fingerprint] as List?) ?? [])
          .cast<Map<String, dynamic>>()
          .map(TerminalProject.FromJson)
          .toList();
      if (mounted) {
        setState(() {
          _All = All;
          _Rows = Rows;
          _Issue = null;
        });
      }
    } catch (_) {
      if (mounted) setState(() => _Issue = '无法读取项目。');
    }
  }

  Future<void> _Edit(int? Index) async {
    final Project = await Navigator.push<TerminalProject>(
      context,
      ColorOsPageRoute(
        (_) => _ProjectEditor(Index == null ? null : _Rows[Index]),
      ),
    );
    if (Project == null || !mounted) return;
    final Rows = [..._Rows];
    if (Index == null) {
      Rows.add(Project);
    } else {
      Rows[Index] = Project;
    }
    final All = {
      ..._All!,
      widget.Fingerprint: Rows.map((P) => P.ToJson()).toList(),
    };
    try {
      await _Store.Write('projects', jsonEncode(All));
      if (mounted) {
        setState(() {
          _Rows = Rows;
          _All = All;
          _Issue = null;
        });
      }
    } catch (_) {
      if (mounted) setState(() => _Issue = '无法保存项目。');
    }
  }

  @override
  Widget build(BuildContext Context) {
    final Dark = Theme.of(Context).brightness == Brightness.dark;
    final Accent = ColorOsPalette.Accent(Dark);
    final Ink = ColorOsPalette.Ink(Dark);
    final Muted = ColorOsPalette.Muted(Dark);
    final Hairline = ColorOsPalette.Hairline(Dark);

    return Column(
      crossAxisAlignment: CrossAxisAlignment.stretch,
      children: [
        Padding(
          padding: const EdgeInsets.fromLTRB(6, 18, 6, 8),
          child: Row(
            children: [
              Text(
                '项目快捷入口',
                style: TextStyle(
                  fontSize: 13,
                  fontWeight: FontWeight.w600,
                  color: Muted,
                ),
              ),
              const Spacer(),
              GestureDetector(
                behavior: HitTestBehavior.opaque,
                onTap: _All == null ? null : () => _Edit(null),
                child: Padding(
                  padding: const EdgeInsets.symmetric(
                    horizontal: 4,
                    vertical: 2,
                  ),
                  child: Text(
                    '+ 添加项目',
                    style: TextStyle(
                      fontSize: 12.5,
                      fontWeight: FontWeight.w600,
                      color: Accent,
                    ),
                  ),
                ),
              ),
            ],
          ),
        ),
        LuminousGlassCard(
          Radius: 22,
          Padding: EdgeInsets.zero,
          Margin: EdgeInsets.zero,
          Child: _Issue != null
              ? Padding(
                  padding: const EdgeInsets.all(16),
                  child: Text(
                    _Issue!,
                    style: TextStyle(fontSize: 13, color: Muted),
                  ),
                )
              : _Rows.isEmpty
              ? Padding(
                  padding: const EdgeInsets.symmetric(
                    horizontal: 16,
                    vertical: 16,
                  ),
                  child: Text(
                    '可登记常用项目目录与一键命令，进入后自动切换工作路径。',
                    style: TextStyle(fontSize: 13, height: 1.45, color: Muted),
                  ),
                )
              : Column(
                  children: [
                    for (var I = 0; I < _Rows.length; ++I) ...[
                      if (I > 0)
                        Divider(
                          height: 0.5,
                          thickness: 0.5,
                          indent: 58,
                          color: Hairline,
                        ),
                      InkWell(
                        onTap: () => widget.Open(_Rows[I]),
                        child: Padding(
                          padding: const EdgeInsets.symmetric(
                            horizontal: 14,
                            vertical: 12,
                          ),
                          child: Row(
                            children: [
                              LuminousIconBadge(
                                Glyph: ColorOsGlyph.Files,
                                Tone: Accent,
                                Size: 34,
                              ),
                              const SizedBox(width: 12),
                              Expanded(
                                child: Column(
                                  crossAxisAlignment: CrossAxisAlignment.start,
                                  children: [
                                    Text(
                                      _Rows[I].Name,
                                      maxLines: 1,
                                      overflow: TextOverflow.ellipsis,
                                      style: TextStyle(
                                        fontSize: 14.5,
                                        fontWeight: FontWeight.w600,
                                        color: Ink,
                                      ),
                                    ),
                                    const SizedBox(height: 2),
                                    Text(
                                      _Rows[I].Directory,
                                      maxLines: 1,
                                      overflow: TextOverflow.ellipsis,
                                      style: TextStyle(
                                        fontFamily: 'monospace',
                                        fontSize: 12,
                                        color: Muted,
                                      ),
                                    ),
                                  ],
                                ),
                              ),
                              IconButton(
                                visualDensity: VisualDensity.compact,
                                tooltip: '编辑项目',
                                icon: Icon(
                                  Icons.edit_outlined,
                                  size: 18,
                                  color: Muted,
                                ),
                                onPressed: () => _Edit(I),
                              ),
                            ],
                          ),
                        ),
                      ),
                    ],
                  ],
                ),
        ),
      ],
    );
  }
}

class _ProjectEditor extends StatefulWidget {
  const _ProjectEditor(this.Project);
  final TerminalProject? Project;
  @override
  State<_ProjectEditor> createState() => _ProjectEditorState();
}

class _ProjectEditorState extends State<_ProjectEditor> {
  late String _Name = widget.Project?.Name ?? '',
      _Path = widget.Project?.Directory ?? '';
  late final _Drafts = [
    for (final Entry
        in (widget.Project?.Commands ?? <String, String>{}).entries)
      [Entry.key, Entry.value],
  ];
  String? _Issue;

  void _Save() {
    try {
      final Commands = <String, String>{};
      for (final Draft in _Drafts) {
        if (Draft[0].isEmpty && Draft[1].isEmpty) continue;
        final Key = Draft[0].trim();
        if (Commands.containsKey(Key)) {
          throw const MobileIssue('同一项目内的命令名称需要区分。');
        }
        Commands[Key] = Draft[1];
      }
      Navigator.pop(
        context,
        TerminalProject.FromJson({
          'name': _Name,
          'directory': _Path,
          'commands': Commands,
        }),
      );
    } on MobileIssue catch (Error) {
      setState(() => _Issue = Error.Message);
    }
  }

  @override
  Widget build(BuildContext Context) {
    final Dark = Theme.of(Context).brightness == Brightness.dark;
    final Accent = ColorOsPalette.Accent(Dark);
    return ColorOsBackdrop(
      Child: Scaffold(
        backgroundColor: Colors.transparent,
        appBar: AppBar(
          leading: Padding(
            padding: const EdgeInsets.all(8),
            child: GlassCircleAction(
              Glyph: ColorOsGlyph.Back,
              TooltipText: '返回',
              OnPressed: () => Navigator.maybePop(Context),
            ),
          ),
          centerTitle: true,
          title: Text(widget.Project == null ? '添加项目' : '编辑项目'),
          actions: [
            Padding(
              padding: const EdgeInsets.only(right: 10),
              child: TextButton(
                onPressed: _Save,
                child: Text(
                  '保存',
                  style: TextStyle(
                    fontSize: 15,
                    fontWeight: FontWeight.w600,
                    color: Accent,
                  ),
                ),
              ),
            ),
          ],
        ),
        body: SafeArea(
          child: ListView(
            padding: const EdgeInsets.fromLTRB(16, 10, 16, 28),
            children: [
              if (_Issue != null) ...[
                LuminousGlassCard(
                  Radius: 18,
                  Padding: const EdgeInsets.all(12),
                  Child: Text(
                    _Issue!,
                    style: const TextStyle(color: Color(0xFFEF4444)),
                  ),
                ),
                const SizedBox(height: 10),
              ],
              const ColorOsSectionTitle('基本信息'),
              LuminousGlassCard(
                Radius: 22,
                Padding: const EdgeInsets.all(16),
                Child: Column(
                  children: [
                    TextFormField(
                      initialValue: _Name,
                      decoration: const InputDecoration(
                        labelText: '项目名称',
                        hintText: '如 LanRemote',
                      ),
                      onChanged: (V) => _Name = V,
                    ),
                    const SizedBox(height: 12),
                    TextFormField(
                      initialValue: _Path,
                      decoration: const InputDecoration(
                        labelText: '主机绝对目录',
                        hintText: r'如 C:\Projects\Demo',
                      ),
                      onChanged: (V) => _Path = V,
                    ),
                  ],
                ),
              ),
              Padding(
                padding: const EdgeInsets.fromLTRB(6, 16, 6, 8),
                child: Row(
                  children: [
                    Text(
                      '常用命令',
                      style: TextStyle(
                        fontSize: 13,
                        fontWeight: FontWeight.w600,
                        color: ColorOsPalette.Muted(Dark),
                      ),
                    ),
                    const Spacer(),
                    GestureDetector(
                      onTap: () => setState(() => _Drafts.add(['', ''])),
                      child: Text(
                        '+ 添加命令',
                        style: TextStyle(
                          fontSize: 12.5,
                          fontWeight: FontWeight.w600,
                          color: Accent,
                        ),
                      ),
                    ),
                  ],
                ),
              ),
              if (_Drafts.isEmpty)
                LuminousGlassCard(
                  Radius: 22,
                  Padding: const EdgeInsets.all(16),
                  Child: Text(
                    '暂无预设命令，可点击右上角添加构建、日志查看等快捷指令。',
                    style: Theme.of(Context).textTheme.bodySmall,
                  ),
                )
              else
                for (var I = 0; I < _Drafts.length; ++I)
                  LuminousGlassCard(
                    Radius: 20,
                    Padding: const EdgeInsets.all(14),
                    Margin: const EdgeInsets.only(bottom: 10),
                    Child: Column(
                      children: [
                        TextFormField(
                          initialValue: _Drafts[I][0],
                          decoration: const InputDecoration(labelText: '命令名称'),
                          onChanged: (V) => _Drafts[I][0] = V,
                        ),
                        const SizedBox(height: 10),
                        TextFormField(
                          initialValue: _Drafts[I][1],
                          decoration: const InputDecoration(labelText: '执行内容'),
                          onChanged: (V) => _Drafts[I][1] = V,
                        ),
                      ],
                    ),
                  ),
            ],
          ),
        ),
      ),
    );
  }
}
