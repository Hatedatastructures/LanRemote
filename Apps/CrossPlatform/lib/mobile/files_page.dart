import 'coloros_style.dart';
import 'dart:async';
import 'dart:io';

import 'package:file_selector_platform_interface/file_selector_platform_interface.dart';
import 'package:material_ui/material_ui.dart';

import 'add_device.dart';
import 'lan_link.dart';
import 'device_identity.dart';
import 'mobile_files.dart';
import 'mobile_pairing.dart';
import 'task_center.dart';
import 'transfer_queue.dart';

/// 移动端双向文件传输页：支持多文件持久化队列、暂停/断点续传、源文件变更重确认及任务中心同步（覆盖 O02）。
class MobileFilesPage extends StatefulWidget {
  const MobileFilesPage(
    this.Peer,
    this.Identity, {
    super.key,
    this.OnConnected,
    this.Tasks,
    this.Queue,
  });

  final VoidCallback? OnConnected;
  final PairedDevice Peer;
  final DeviceIdentity Identity;
  final TaskCenterController? Tasks;
  final TransferQueueController? Queue;

  @override
  State<MobileFilesPage> createState() => _MobileFilesPageState();
}

class _MobileFilesPageState extends State<MobileFilesPage> {
  MobileFiles? _Session;
  late final TransferQueueController _Queue =
      widget.Queue ?? TransferQueueController(Tasks: widget.Tasks);
  final _Saved = <File>[];
  final _Pending = <String, XFile>{};
  String? _ActiveId;
  int _LastProgress = 0;

  void _SyncTransfer() {
    final Id = _ActiveId;
    if (Id == null) return;
    final Entry = _Queue.All.where((E) => E.Id == Id).firstOrNull;
    if (Entry == null || Entry.State == TransferState.Cancelled) {
      _Session?.Close();
    } else {
      _Session?.SetPaused(
        Entry.State == TransferState.Paused ||
            Entry.State == TransferState.NeedsConfirm,
      );
    }
  }

  void _SendNext() {
    if (!mounted ||
        _ActiveId != null ||
        _Session?.Ready != true ||
        _Session!.Busy)
      return;
    for (final Id in _Pending.keys.toList()) {
      final Source = _Pending.remove(Id)!;
      if (!_Queue.All.any((E) => E.Id == Id && E.State == TransferState.Queued))
        continue;
      _ActiveId = Id;
      _LastProgress = 0;
      _Session!.Queue(Source);
      break;
    }
  }

  Future<void> _Finish(bool Accepted) async {
    final Id = _ActiveId;
    _ActiveId = null;
    if (!mounted || Id == null) return;
    if (Accepted) {
      await _Queue.Complete(Id);
    } else {
      await _Queue.Fail(Id, '对方已拒收');
    }
  }

  String _Status = '正在连接电脑…';
  bool _Running = false;
  bool _Picking = false;

  @override
  void initState() {
    super.initState();
    _Queue.addListener(_SyncTransfer);
    if (widget.Queue == null) unawaited(_Queue.Load());
    unawaited(_Connect());
  }

  Future<void> _Connect() async {
    if (_Running) return;
    setState(() {
      _Running = true;
      _Status = '正在连接电脑…';
    });
    try {
      final Root = await Inbox.ForPeer(widget.Peer.Fingerprint);
      final Existing = await Inbox.ListReceived(Root);
      if (!mounted) return;
      _Saved
        ..clear()
        ..addAll(Existing);
      final Session = MobileFiles(
        widget.Peer,
        widget.Identity,
        Root,
        _Accept,
        _Report,
        (File Value) {
          if (mounted) setState(() => _Saved.insert(0, Value));
        },
      );
      Session.OnConnected = widget.OnConnected;
      Session.OnIdle = _SendNext;
      Session.OnIncoming = (Name, Size) async {
        if (!mounted) throw const MobileIssue('文件会话已关闭。');
        _LastProgress = 0;
        final Entry = await _Queue.Enqueue(
          DeviceFingerprint: widget.Peer.Fingerprint,
          DeviceName: widget.Peer.Name,
          Direction: TransferDirection.Download,
          FileName: Name,
          LocalPath: '',
          TotalBytes: Size,
        );
        _ActiveId = Entry.Id;
      };
      Session.OnProgress = (Count) async {
        final Id = _ActiveId;
        if (Id == null || !mounted) return;
        final Now = DateTime.now().millisecondsSinceEpoch;
        if (Now - _LastProgress < 250) return;
        _LastProgress = Now;
        await _Queue.Advance(Id, Count);
      };
      Session.OnFinished = _Finish;
      _Session = Session;
      await Session.Run();
    } catch (Error) {
      _Report(ConnectionMessage(Error));
    } finally {
      final Id = _ActiveId;
      _ActiveId = null;
      if (mounted &&
          Id != null &&
          _Queue.All.any(
            (E) => E.Id == Id && E.State != TransferState.Cancelled,
          )) {
        await _Queue.Fail(Id, '会话已中断，上传需重新发送，接收需对方重发');
      }
      if (mounted) setState(() => _Running = false);
    }
  }

  Future<bool> _Accept(String Name, int Size) async {
    if (!mounted ||
        WidgetsBinding.instance.lifecycleState != AppLifecycleState.resumed) {
      return false;
    }
    return await showDialog<bool>(
          context: context,
          builder: (Context) => AlertDialog(
            title: Text('接收来自 ${widget.Peer.Name} 的文件？'),
            content: Text('$Name\n$Size 字节\n保存至此设备的 LanRemote 收件箱。'),
            actions: [
              TextButton(
                onPressed: () => Navigator.pop(Context, false),
                child: const Text('拒收'),
              ),
              FilledButton(
                onPressed: () => Navigator.pop(Context, true),
                child: const Text('接收'),
              ),
            ],
          ),
        ) ??
        false;
  }

  void _Report(String Message) {
    if (mounted) setState(() => _Status = Message);
  }

  Future<void> _Pick() async {
    if (_Picking) return;
    setState(() => _Picking = true);
    try {
      final Sources = await FileSelectorPlatform.instance.openFiles();
      if (!mounted || Sources.isEmpty) return;
      for (final Source in Sources) {
        final Size = await Source.length();
        final LocalFile = Source.path.isNotEmpty ? File(Source.path) : null;
        final ModifiedMs = LocalFile != null && await LocalFile.exists()
            ? (await LocalFile.stat()).modified.millisecondsSinceEpoch
            : 0;
        if (!mounted) return;
        final Entry = await _Queue.Enqueue(
          DeviceFingerprint: widget.Peer.Fingerprint,
          DeviceName: widget.Peer.Name,
          Direction: TransferDirection.Upload,
          FileName: Source.name,
          LocalPath: Source.path,
          TotalBytes: Size,
          SourceModifiedMs: ModifiedMs,
        );
        _Pending[Entry.Id] = Source;
      }
      _SendNext();
    } catch (Error) {
      _Report(ConnectionMessage(Error));
    } finally {
      if (mounted) setState(() => _Picking = false);
    }
  }

  Future<void> _ResumeEntry(TransferEntry Entry) async {
    if (_Session?.Ready != true) {
      _Report('请先重新连接文件会话。');
      return;
    }
    final State = await _Queue.PrepareResume(Entry.Id);
    if (!mounted) return;
    if (State == TransferState.NeedsConfirm) {
      final Resend = await showDialog<bool>(
        context: context,
        builder: (Dialog) => AlertDialog(
          title: const Text('源文件已修改'),
          content: Text('${Entry.FileName} 在暂停期间发生变化，需从头重新发送以保证文件完整性。是否继续？'),
          actions: [
            TextButton(
              onPressed: () => Navigator.pop(Dialog, false),
              child: const Text('取消'),
            ),
            FilledButton(
              onPressed: () => Navigator.pop(Dialog, true),
              child: const Text('重新发送'),
            ),
          ],
        ),
      );
      if (Resend == true && Entry.LocalPath.isNotEmpty) {
        if (!mounted) return;
        if (_ActiveId == Entry.Id) {
          _Session?.Close();
          _Report('文件已变化，请重新连接后再次选择文件。');
          return;
        }
        final Source = XFile(Entry.LocalPath, name: Entry.FileName);
        final NewEntry = await _Queue.Enqueue(
          DeviceFingerprint: Entry.DeviceFingerprint,
          DeviceName: Entry.DeviceName,
          Direction: TransferDirection.Upload,
          FileName: Entry.FileName,
          LocalPath: Entry.LocalPath,
          TotalBytes: await Source.length(),
          SourceModifiedMs: (await File(
            Entry.LocalPath,
          ).stat()).modified.millisecondsSinceEpoch,
        );
        await _Queue.Cancel(Entry.Id);
        _Pending[NewEntry.Id] = Source;
        _SendNext();
      }
    } else if (State == TransferState.Queued && Entry.LocalPath.isNotEmpty) {
      if (_ActiveId != Entry.Id) {
        _Pending[Entry.Id] = XFile(Entry.LocalPath, name: Entry.FileName);
        _SendNext();
      }
    }
  }

  Future<void> _Export(File Source) async {
    try {
      if (await Inbox.Export(Source)) _Report('文件已导出。');
    } catch (Error) {
      _Report(ConnectionMessage(Error));
    }
  }

  @override
  void dispose() {
    _Queue.removeListener(_SyncTransfer);
    _Session?.Close();
    final Id = _ActiveId;
    _ActiveId = null;
    if (Id != null && widget.Queue != null) unawaited(_Queue.Fail(Id, '会话已结束'));
    if (widget.Queue == null) _Queue.dispose();
    super.dispose();
  }

  @override
  Widget build(BuildContext Context) => Scaffold(
    appBar: AppBar(title: Text('${widget.Peer.Name} · 文件与传输队列')),
    body: MobileContent(
      child: ListenableBuilder(
        listenable: _Queue,
        builder: (Context, _) {
          final QueueItems = _Queue.ForDevice(widget.Peer.Fingerprint);
          return ListView(
            padding: const EdgeInsets.all(16),
            children: [
              Semantics(liveRegion: true, child: Text(_Status)),
              const SizedBox(height: 12),
              Wrap(
                spacing: 8,
                children: [
                  FilledButton.icon(
                    onPressed: !_Picking && _Session?.Ready == true
                        ? _Pick
                        : null,
                    icon: const Icon(Icons.upload_file),
                    label: const Text('选择文件入队发送'),
                  ),
                  if (!_Running)
                    OutlinedButton(
                      onPressed: _Connect,
                      child: const Text('重新连接'),
                    ),
                  if (_Running && _Session?.Ready == true)
                    TextButton(
                      onPressed: () {
                        _Session?.Close();
                        _Report('文件会话已结束。');
                      },
                      child: const Text('结束会话'),
                    ),
                ],
              ),
              if (QueueItems.isNotEmpty) ...[
                const SizedBox(height: 16),
                Text('传输队列', style: Theme.of(Context).textTheme.titleSmall),
                for (final Entry in QueueItems)
                  Card(
                    child: Padding(
                      padding: const EdgeInsets.all(10),
                      child: Column(
                        crossAxisAlignment: CrossAxisAlignment.start,
                        children: [
                          ListTile(
                            dense: true,
                            contentPadding: EdgeInsets.zero,
                            leading: Icon(
                              Entry.Direction == TransferDirection.Upload
                                  ? Icons.upload
                                  : Icons.download,
                            ),
                            title: Text(Entry.FileName),
                            subtitle: Text(
                              '${Entry.Message} · ${Entry.TransferredBytes}/${Entry.TotalBytes} 字节',
                            ),
                            trailing: Wrap(
                              spacing: 4,
                              children: [
                                if (Entry.State == TransferState.Running)
                                  IconButton(
                                    tooltip: '暂停',
                                    icon: const Icon(Icons.pause),
                                    onPressed: () =>
                                        unawaited(_Queue.Pause(Entry.Id)),
                                  ),
                                if ((Entry.Direction ==
                                            TransferDirection.Upload ||
                                        Entry.Id == _ActiveId) &&
                                    (Entry.State == TransferState.Paused ||
                                        Entry.State == TransferState.Failed ||
                                        Entry.State ==
                                            TransferState.NeedsConfirm ||
                                        (Entry.State == TransferState.Queued &&
                                            !_Pending.containsKey(Entry.Id) &&
                                            _ActiveId != Entry.Id)))
                                  IconButton(
                                    tooltip: '继续/重试',
                                    icon: const Icon(Icons.play_arrow),
                                    onPressed: () =>
                                        unawaited(_ResumeEntry(Entry)),
                                  ),
                                if (Entry.State != TransferState.Completed &&
                                    Entry.State != TransferState.Cancelled)
                                  IconButton(
                                    tooltip: '取消并清理残片',
                                    icon: const Icon(Icons.cancel_outlined),
                                    onPressed: () =>
                                        unawaited(_Queue.Cancel(Entry.Id)),
                                  ),
                              ],
                            ),
                          ),
                          if (Entry.State == TransferState.Running ||
                              Entry.State == TransferState.Paused)
                            LinearProgressIndicator(value: Entry.Progress),
                        ],
                      ),
                    ),
                  ),
              ],
              if (_Saved.isNotEmpty) ...[
                const SizedBox(height: 16),
                Text('已接收文件', style: Theme.of(Context).textTheme.titleSmall),
                for (final Received in _Saved)
                  ListTile(
                    contentPadding: EdgeInsets.zero,
                    leading: const Icon(Icons.insert_drive_file_outlined),
                    title: Text(Received.uri.pathSegments.last),
                    trailing: TextButton(
                      onPressed: () => _Export(Received),
                      child: const Text('导出'),
                    ),
                  ),
              ],
            ],
          );
        },
      ),
    ),
  );
}
