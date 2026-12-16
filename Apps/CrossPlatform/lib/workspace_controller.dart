import 'dart:async';

import 'package:flutter/foundation.dart';
import 'package:flutter/services.dart';

import 'workspace.dart';

String CommandMessage(Object Error) {
  if (Error is MissingPluginException) return '此版本尚未提供这项功能。';
  if (Error is PlatformException && Error.message?.trim().isNotEmpty == true) {
    return Error.message!.trim();
  }
  return '操作未完成，请重试。';
}

class WorkspaceController extends ChangeNotifier {
  WorkspaceController(this.Bridge);

  final Workspace Bridge;
  WorkspaceSnapshot? View;
  String? ConnectionIssue;
  bool InstalledReceiverAvailableOnError = false;
  String? SelectedInterface;
  StreamSubscription<dynamic>? _Events;
  int _EventCount = 0;
  int _ReadTicket = 0;
  bool _Disposed = false;
  final _Busy = <String>{};
  final _Issues = <String, String>{};

  bool Busy(String Area) => _Busy.contains(Area);
  String? Issue(String Area) => _Issues[Area];

  bool get HasDeviceIssues => _Issues.keys.any(
    (Area) => Area.startsWith('device-') || Area.startsWith('phoneActivate-'),
  );

  bool CanStartConnection(WorkspaceSnapshot Snapshot, RemoteDevice Device) =>
      Snapshot.CanConnect &&
      !Busy('device-${Device.Id}') &&
      (!Device.Account || Device.CanOpen);

  void Report(String Area, String? Issue) {
    if (_Disposed) return;
    if (Issue == null) {
      _Issues.remove(Area);
    } else {
      _Issues[Area] = Issue;
    }
    notifyListeners();
  }

  Future<void> Refresh() async {
    final Ticket = ++_ReadTicket;
    final Before = _EventCount;
    bool Current() =>
        !_Disposed && Ticket == _ReadTicket && Before == _EventCount;
    try {
      final Next = await Bridge.SnapshotValue();
      if (!Current()) return;
      // A legacy MethodChannel-only bridge has no stream to activate.
      if (Next.SupportsEvents && _Events == null) _Subscribe();
      _Accept(Next);
    } on Exception catch (Error) {
      if (Current()) {
        final Details = Error is PlatformException ? Error.details : null;
        InstalledReceiverAvailableOnError =
            Details is Map && Details['installedReceiverAvailable'] == true;
        ConnectionIssue = Error is MissingPluginException
            ? '此系统的远控服务尚未接入。'
            : CommandMessage(Error);
        notifyListeners();
      }
    }
  }

  void _Subscribe() {
    _Events = Workspace.Events.receiveBroadcastStream()
        .map((Data) => WorkspaceSnapshot(Data as Fields))
        .listen(
          (Next) {
            if (_Disposed) return;
            ++_EventCount;
            _Accept(Next);
          },
          onError: (Object Error) {
            if (_Disposed) return;
            ConnectionIssue = CommandMessage(Error);
            notifyListeners();
          },
          onDone: () {
            if (_Disposed) return;
            _Events = null;
            ConnectionIssue = '设备状态更新已中断。';
            notifyListeners();
          },
        );
  }

  void _Accept(WorkspaceSnapshot Next) {
    final Previous = View;
    if (Previous?.Generation != Next.Generation ||
        Previous?.Active != Next.Active) {
      _Issues.remove('session');
      _Issues.remove('file');
      _Issues.remove('clipboard');
      _Issues.remove('audio');
    }
    if (Previous?.File.Id != Next.File.Id) _Issues.remove('file');
    if (Previous?.Approval?['id'] != Next.Approval?['id'])
      _Issues.remove('approval');
    if (Next.Accepting || !Next.Interfaces.contains(SelectedInterface)) {
      SelectedInterface = Next.Interface;
    }
    View = Next;
    ConnectionIssue = null;
    InstalledReceiverAvailableOnError = false;
    notifyListeners();
  }

  void ChooseInterface(String? Address) {
    SelectedInterface = Address;
    notifyListeners();
  }

  // Dialogs keep their draft and display the returned error next to its fields.
  Future<String?> Submit(String Name, [Fields? Data]) async {
    try {
      await Bridge.Command(Name, Data);
      if (!_Disposed && _Events == null) await Refresh();
      return null;
    } on Exception catch (Error) {
      return CommandMessage(Error);
    }
  }

  Future<void> Run(String Area, String Name, [Fields? Data]) async {
    if (_Disposed || !_Busy.add(Area)) return;
    _Issues.remove(Area);
    notifyListeners();
    try {
      final Error = await Submit(Name, Data);
      if (Error != null && !_Disposed) _Issues[Area] = Error;
    } finally {
      _Busy.remove(Area);
      if (!_Disposed) notifyListeners();
    }
  }

  @override
  void dispose() {
    _Disposed = true;
    unawaited(_Events?.cancel());
    super.dispose();
  }
}
