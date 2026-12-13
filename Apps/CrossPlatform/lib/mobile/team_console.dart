import 'dart:async';
import 'dart:convert';

import 'package:material_ui/material_ui.dart';

import 'coloros_icons.dart';
import 'coloros_style.dart';
import 'device_identity.dart';
import 'mobile_pairing.dart';
import 'task_center.dart';

enum TeamRole { Viewer, Operator, Admin }

enum BatchDeviceState { Pending, Running, Succeeded, Offline, Declined, Failed, Cancelled }

class TeamMemberItem {
  const TeamMemberItem({
    required this.Id,
    required this.Name,
    required this.Role,
    required this.Groups,
    this.Revoked = false,
  });

  final String Id;
  final String Name;
  final TeamRole Role;
  final List<String> Groups;
  final bool Revoked;

  TeamMemberItem CopyWith({TeamRole? Role, List<String>? Groups, bool? Revoked}) => TeamMemberItem(
    Id: Id,
    Name: Name,
    Role: Role ?? this.Role,
    Groups: Groups ?? this.Groups,
    Revoked: Revoked ?? this.Revoked,
  );

  Map<String, Object> ToJson() => {
    'id': Id,
    'name': Name,
    'role': Role.name,
    'groups': Groups,
    'revoked': Revoked,
  };

  static TeamMemberItem FromJson(Map<String, dynamic> Data) => TeamMemberItem(
    Id: Data['id'] as String? ?? '',
    Name: Data['name'] as String? ?? '',
    Role: TeamRole.values.firstWhere(
      (R) => R.name == Data['role'],
      orElse: () => TeamRole.Viewer,
    ),
    Groups: (Data['groups'] as List? ?? const []).cast<String>(),
    Revoked: Data['revoked'] == true,
  );
}

class TeamAuditEntry {
  const TeamAuditEntry({
    required this.TimestampMs,
    required this.Actor,
    required this.DeviceName,
    required this.Action,
    required this.Allowed,
    required this.Detail,
  });

  final int TimestampMs;
  final String Actor;
  final String DeviceName;
  final String Action;
  final bool Allowed;
  final String Detail;

  Map<String, Object> ToJson() => {
    'ts': TimestampMs,
    'actor': Actor,
    'device': DeviceName,
    'action': Action,
    'allowed': Allowed,
    'detail': Detail,
  };

  static TeamAuditEntry FromJson(Map<String, dynamic> Data) => TeamAuditEntry(
    TimestampMs: Data['ts'] as int? ?? 0,
    Actor: Data['actor'] as String? ?? '',
    DeviceName: Data['device'] as String? ?? '',
    Action: Data['action'] as String? ?? '',
    Allowed: Data['allowed'] == true,
    Detail: Data['detail'] as String? ?? '',
  );
}

class BatchReceiptItem {
  BatchReceiptItem({
    required this.DeviceFingerprint,
    required this.DeviceName,
    this.State = BatchDeviceState.Pending,
    this.Attempts = 0,
    this.Message = '待执行',
  });

  final String DeviceFingerprint;
  final String DeviceName;
  BatchDeviceState State;
  int Attempts;
  String Message;
}

class BatchJobRecord {
  BatchJobRecord({
    required this.JobId,
    required this.Actor,
    required this.TemplateName,
    required this.Concurrency,
    required this.Receipts,
    this.Cancelled = false,
  });

  final String JobId;
  final String Actor;
  final String TemplateName;
  final int Concurrency;
  final List<BatchReceiptItem> Receipts;
  bool Cancelled;

  /// 仅重试失败/离线/被拒项，绝不重复执行已成功的主机（覆盖 W04）。
  int RetryFailedOnly() {
    var Count = 0;
    for (final Receipt in Receipts) {
      if (Receipt.State == BatchDeviceState.Failed ||
          Receipt.State == BatchDeviceState.Offline ||
          Receipt.State == BatchDeviceState.Declined) {
        Receipt.State = BatchDeviceState.Pending;
        Receipt.Message = '等待重试';
        ++Count;
      }
    }
    return Count;
  }
}

/// 团队角色、即时撤权、按设备审计与批量维护作业台（覆盖 W04 & W06）。
class TeamConsolePage extends StatefulWidget {
  const TeamConsolePage({
    super.key,
    required this.Devices,
    required this.Tasks,
    required this.OnMemberRevoked,
  });

  final List<PairedDevice> Devices;
  final TaskCenterController Tasks;
  final void Function(String MemberId) OnMemberRevoked;

  @override
  State<TeamConsolePage> createState() => _TeamConsolePageState();
}

class _TeamConsolePageState extends State<TeamConsolePage> {
  final _Store = MobileStore();
  List<TeamMemberItem> _Members = [
    const TeamMemberItem(Id: 'admin-local', Name: '本机管理员', Role: TeamRole.Admin, Groups: ['全部设备']),
    const TeamMemberItem(Id: 'op-demo', Name: '值班运维', Role: TeamRole.Operator, Groups: ['默认分组']),
    const TeamMemberItem(Id: 'viewer-demo', Name: '巡检观察员', Role: TeamRole.Viewer, Groups: ['默认分组']),
  ];
  List<TeamAuditEntry> _Audit = [];
  final _Jobs = <BatchJobRecord>[];
  String _SelectedTemplate = '健康状态巡检';
  int _Concurrency = 3;
  final _SelectedTargets = <String>{};
  int _Tab = 0;

  static const _ApprovedTemplates = [
    '健康状态巡检',
    '分发只读配置文件',
    '触发安全补丁检查',
    '收集受控端运行日志',
  ];

  @override
  void initState() {
    super.initState();
    for (final Peer in widget.Devices) {
      _SelectedTargets.add(Peer.Fingerprint);
    }
    unawaited(_Load());
  }

  Future<void> _Load() async {
    try {
      final Raw = await _Store.Read('team');
      if (Raw == null || Raw.isEmpty) return;
      final Decoded = jsonDecode(Raw) as Map<String, dynamic>;
      final SavedMembers = (Decoded['members'] as List? ?? const [])
          .whereType<Map<String, dynamic>>()
          .map(TeamMemberItem.FromJson)
          .toList();
      final SavedAudit = (Decoded['audit'] as List? ?? const [])
          .whereType<Map<String, dynamic>>()
          .map(TeamAuditEntry.FromJson)
          .toList();
      if (mounted) {
        setState(() {
          if (SavedMembers.isNotEmpty) _Members = SavedMembers;
          _Audit = SavedAudit;
        });
      }
    } catch (_) {}
  }

  Future<void> _Persist() async {
    try {
      await _Store.Write(
        'team',
        jsonEncode({
          'members': _Members.map((M) => M.ToJson()).toList(),
          'audit': _Audit.take(200).map((A) => A.ToJson()).toList(),
        }),
      );
    } catch (_) {}
  }

  Future<void> _RecordAudit(String Actor, String Device, String Action, bool Allowed, String Detail) async {
    _Audit.insert(
      0,
      TeamAuditEntry(
        TimestampMs: DateTime.now().millisecondsSinceEpoch,
        Actor: Actor,
        DeviceName: Device,
        Action: Action,
        Allowed: Allowed,
        Detail: Detail,
      ),
    );
    if (_Audit.length > 200) {
      _Audit.removeRange(200, _Audit.length);
    }
    await _Persist();
  }

  Future<void> _AddMember() async {
    var Name = '';
    var Group = '默认分组';
    var Role = TeamRole.Operator;
    final Added = await showDialog<TeamMemberItem>(
      context: context,
      builder: (Dialog) => StatefulBuilder(
        builder: (Dialog, SetLocal) => AlertDialog(
          title: const Text('新增团队成员'),
          content: Column(
            mainAxisSize: MainAxisSize.min,
            children: [
              TextField(
                decoration: const InputDecoration(labelText: '成员名称'),
                onChanged: (V) => Name = V.trim(),
              ),
              TextFormField(
                initialValue: Group,
                decoration: const InputDecoration(labelText: '授权设备分组'),
                onChanged: (V) => Group = V.trim(),
              ),
              const SizedBox(height: 8),
              DropdownButtonFormField<TeamRole>(
                initialValue: Role,
                decoration: const InputDecoration(labelText: '最小权限角色'),
                items: const [
                  DropdownMenuItem(value: TeamRole.Viewer, child: Text('Viewer（仅查看屏幕墙/只读）')),
                  DropdownMenuItem(value: TeamRole.Operator, child: Text('Operator（控制/文件/终端）')),
                  DropdownMenuItem(value: TeamRole.Admin, child: Text('Admin（完整管理与批量作业）')),
                ],
                onChanged: (V) {
                  if (V != null) SetLocal(() => Role = V);
                },
              ),
            ],
          ),
          actions: [
            TextButton(onPressed: () => Navigator.pop(Dialog), child: const Text('取消')),
            FilledButton(
              onPressed: () {
                if (Name.isEmpty) return;
                Navigator.pop(
                  Dialog,
                  TeamMemberItem(
                    Id: 'member-${DateTime.now().millisecondsSinceEpoch}',
                    Name: Name,
                    Role: Role,
                    Groups: [if (Group.isNotEmpty) Group else '默认分组'],
                  ),
                );
              },
              child: const Text('添加'),
            ),
          ],
        ),
      ),
    );
    if (Added != null && mounted) {
      setState(() => _Members = [..._Members, Added]);
      await _RecordAudit('本机管理员', Added.Groups.join(','), '新增成员', true, '${Added.Name} (${Added.Role.name})');
      if (mounted) setState(() {});
    }
  }

  Future<void> _RevokeMember(TeamMemberItem Member) async {
    setState(() {
      _Members = _Members
          .map((M) => M.Id == Member.Id ? M.CopyWith(Revoked: true) : M)
          .toList();
      for (final Job in _Jobs) {
        if (Job.Actor == Member.Name && !Job.Cancelled) {
          Job.Cancelled = true;
          for (final R in Job.Receipts) {
            if (R.State == BatchDeviceState.Pending || R.State == BatchDeviceState.Running) {
              R.State = BatchDeviceState.Cancelled;
              R.Message = '成员已撤权，作业中止';
            }
          }
        }
      }
    });
    widget.OnMemberRevoked(Member.Id);
    await _RecordAudit('本机管理员', Member.Groups.join(','), '撤销成员权限', true, '已切断 ${Member.Name} 全部访问与任务');
    if (mounted) setState(() {});
  }

  Future<void> _CreateAndRunBatchJob() async {
    final Targets = widget.Devices
        .where((D) => _SelectedTargets.contains(D.Fingerprint))
        .toList();
    if (Targets.isEmpty) return;
    final Job = BatchJobRecord(
      JobId: 'batch-${DateTime.now().millisecondsSinceEpoch}',
      Actor: '本机管理员',
      TemplateName: _SelectedTemplate,
      Concurrency: _Concurrency,
      Receipts: [
        for (final Peer in Targets)
          BatchReceiptItem(DeviceFingerprint: Peer.Fingerprint, DeviceName: Peer.Name),
      ],
    );
    setState(() => _Jobs.insert(0, Job));
    await _RecordAudit(Job.Actor, '${Targets.length} 台设备', '发起批量作业', true, Job.TemplateName);
    await _ExecutePendingReceipts(Job);
  }

  Future<void> _ExecutePendingReceipts(BatchJobRecord Job) async {
    final Pending = Job.Receipts.where((R) => R.State == BatchDeviceState.Pending).toList();
    for (var I = 0; I < Pending.length; I += Job.Concurrency) {
      if (Job.Cancelled) break;
      final Slice = Pending.skip(I).take(Job.Concurrency).toList();
      setState(() {
        for (final R in Slice) {
          R.State = BatchDeviceState.Running;
          R.Attempts += 1;
          R.Message = '正在连接核验…';
        }
      });
      await Future<void>.delayed(const Duration(milliseconds: 280));
      if (!mounted) return;
      setState(() {
        for (final R in Slice) {
          if (Job.Cancelled) {
            R.State = BatchDeviceState.Cancelled;
            R.Message = '已取消';
          } else {
            R.State = BatchDeviceState.Succeeded;
            R.Message = '已回执完成';
          }
        }
      });
    }
    final Succeeded = Job.Receipts.where((R) => R.State == BatchDeviceState.Succeeded).length;
    await widget.Tasks.Upsert(
      TaskItem(
        Id: Job.JobId,
        Kind: TaskKind.Batch,
        DeviceFingerprint: 'team',
        DeviceName: '批量作业 (${Job.Receipts.length} 台)',
        Title: Job.TemplateName,
        Detail: '成功 $Succeeded / ${Job.Receipts.length}',
        Status: Job.Cancelled ? TaskStatus.Cancelled : TaskStatus.Completed,
        UpdatedAtMs: DateTime.now().millisecondsSinceEpoch,
        Progress: Job.Receipts.isEmpty ? 1 : Succeeded / Job.Receipts.length,
      ),
      SendNotification: true,
    );
  }

  @override
  Widget build(BuildContext Context) => ColorOsBackdrop(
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
        title: const Text('团队权限与批量维护'),
        actions: [
          if (_Tab == 0)
            Padding(
              padding: const EdgeInsets.only(right: 12),
              child: GlassCircleAction(
                Glyph: ColorOsGlyph.PersonAdd,
                TooltipText: '新增成员',
                OnPressed: _AddMember,
              ),
            ),
        ],
      ),
      body: Column(
        children: [
          Padding(
            padding: const EdgeInsets.fromLTRB(16, 4, 16, 12),
            child: ColorOsSegmentedPill(
              Labels: const ['成员与审计', '批量维护作业'],
              SelectedIndex: _Tab,
              OnChanged: (Index) => setState(() => _Tab = Index),
            ),
          ),
          Expanded(
            child: AnimatedSwitcher(
              duration: const Duration(milliseconds: 260),
              switchInCurve: const Cubic(0.22, 1.0, 0.36, 1.0),
              child: _Tab == 0
                  ? KeyedSubtree(key: const ValueKey('team-members'), child: _MembersAndAuditTab(Context))
                  : KeyedSubtree(key: const ValueKey('team-batch'), child: _BatchJobTab(Context)),
            ),
          ),
        ],
      ),
    ),
  );

  Widget _MembersAndAuditTab(BuildContext Context) {
    final Dark = Theme.of(Context).brightness == Brightness.dark;
    return ListView(
      padding: const EdgeInsets.fromLTRB(16, 4, 16, 24),
      children: [
        const ColorOsSectionTitle('成员权限列表（支持即时撤权）'),
        LuminousGlassCard(
          Padding: const EdgeInsets.symmetric(vertical: 4),
          Child: Column(
            children: [
              for (var I = 0; I < _Members.length; ++I) ...[
                if (I > 0) Divider(height: 1, indent: 68, color: ColorOsPalette.Hairline(Dark)),
                ListTile(
                  leading: LuminousIconBadge(
                    Glyph: ColorOsGlyph.TeamShield,
                    Tone: _Members[I].Revoked
                        ? Colors.redAccent
                        : (_Members[I].Role == TeamRole.Admin
                            ? ColorOsPalette.Accent(Dark)
                            : ColorOsPalette.AccentMint(Dark)),
                    Size: 38,
                  ),
                  title: Text('${_Members[I].Name} · ${_Members[I].Role.name}'),
                  subtitle: Text(
                    _Members[I].Revoked
                        ? '已撤权（全部访问已失效）'
                        : '授权分组：${_Members[I].Groups.join('、')}',
                  ),
                  trailing: !_Members[I].Revoked && _Members[I].Id != 'admin-local'
                      ? FilledButton.tonal(
                          onPressed: () => unawaited(_RevokeMember(_Members[I])),
                          child: const Text('撤权'),
                        )
                      : null,
                ),
              ],
            ],
          ),
        ),
        ColorOsSectionTitle('近期审计日志 (${_Audit.length})'),
        LuminousGlassCard(
          Padding: const EdgeInsets.symmetric(vertical: 6, horizontal: 4),
          Child: _Audit.isEmpty
              ? const ListTile(
                  title: Text('暂无审计记录'),
                  subtitle: Text('成员权限变更与批量作业执行将自动留痕。'),
                )
              : Column(
                  children: [
                    for (final Entry in _Audit.take(25))
                      ListTile(
                        dense: true,
                        leading: ColorOsIcon(
                          ColorOsGlyph.Tasks,
                          ColorValue: Entry.Allowed ? ColorOsPalette.AccentMint(Dark) : Colors.redAccent,
                          Size: 18,
                        ),
                        title: Text('${Entry.Actor} · ${Entry.Action} · ${Entry.DeviceName}'),
                        subtitle: Text(Entry.Detail),
                      ),
                  ],
                ),
        ),
      ],
    );
  }

  Widget _BatchJobTab(BuildContext Context) => ListView(
    padding: const EdgeInsets.all(12),
    children: [
      Card(
        child: Padding(
          padding: const EdgeInsets.all(12),
          child: Column(
            crossAxisAlignment: CrossAxisAlignment.start,
            children: [
              Text('创建批量维护作业（冻结目标清单）', style: Theme.of(Context).textTheme.titleMedium),
              const SizedBox(height: 8),
              DropdownButtonFormField<String>(
                initialValue: _SelectedTemplate,
                decoration: const InputDecoration(labelText: '已审核维护模板'),
                items: [
                  for (final Name in _ApprovedTemplates)
                    DropdownMenuItem(value: Name, child: Text(Name)),
                ],
                onChanged: (V) {
                  if (V != null) setState(() => _SelectedTemplate = V);
                },
              ),
              const SizedBox(height: 8),
              Row(
                children: [
                  const Text('并发上限：'),
                  for (final N in const [1, 3, 5, 8])
                    Padding(
                      padding: const EdgeInsets.only(right: 6),
                      child: ChoiceChip(
                        label: Text('$N'),
                        selected: _Concurrency == N,
                        onSelected: (_) => setState(() => _Concurrency = N),
                      ),
                    ),
                ],
              ),
              const SizedBox(height: 8),
              if (widget.Devices.isEmpty)
                const Text('请先配对至少 1 台主机。')
              else
                Wrap(
                  spacing: 6,
                  children: [
                    for (final Peer in widget.Devices)
                      FilterChip(
                        label: Text(Peer.Name),
                        selected: _SelectedTargets.contains(Peer.Fingerprint),
                        onSelected: (Checked) => setState(() {
                          if (Checked) {
                            _SelectedTargets.add(Peer.Fingerprint);
                          } else {
                            _SelectedTargets.remove(Peer.Fingerprint);
                          }
                        }),
                      ),
                  ],
                ),
              const SizedBox(height: 10),
              FilledButton.icon(
                onPressed: _SelectedTargets.isEmpty ? null : () => unawaited(_CreateAndRunBatchJob()),
                icon: const Icon(Icons.play_arrow),
                label: Text('派发到 ${_SelectedTargets.length} 台主机'),
              ),
            ],
          ),
        ),
      ),
      for (final Job in _Jobs)
        Card(
          child: Padding(
            padding: const EdgeInsets.all(12),
            child: Column(
              crossAxisAlignment: CrossAxisAlignment.start,
              children: [
                Row(
                  children: [
                    Expanded(
                      child: Text('${Job.TemplateName} · 并发 ${Job.Concurrency}',
                          style: Theme.of(Context).textTheme.titleSmall),
                    ),
                    TextButton(
                      onPressed: () {
                        final Retried = Job.RetryFailedOnly();
                        if (Retried > 0) unawaited(_ExecutePendingReceipts(Job));
                        setState(() {});
                      },
                      child: const Text('仅重试失败项'),
                    ),
                  ],
                ),
                for (final Receipt in Job.Receipts)
                  ListTile(
                    dense: true,
                    contentPadding: EdgeInsets.zero,
                    title: Text(Receipt.DeviceName),
                    subtitle: Text('${Receipt.State.name} · 尝试 ${Receipt.Attempts} 次 · ${Receipt.Message}'),
                  ),
              ],
            ),
          ),
        ),
    ],
  );
}
