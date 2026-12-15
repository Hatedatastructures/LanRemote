import 'package:material_ui/material_ui.dart';

import 'winui3_controls.dart';
import 'workspace.dart';
import 'workspace_controller.dart';
import 'workspace_widgets.dart';

String _PeerName(WorkspaceSnapshot View) =>
    View.Session.split(' · ').skip(1).join(' · ').trim();

class SessionArea extends StatelessWidget {
  const SessionArea(
    this.Model, {
    super.key,
    required this.OpenFiles,
    required this.Fingerprint,
    this.Windowed = false,
    this.OnCover = false,
  });
  final WorkspaceController Model;
  final VoidCallback OpenFiles;
  final ValueChanged<String> Fingerprint;
  final bool Windowed, OnCover;

  // 匹配唯一的主控会话，文件进度单独显示在封面外。
  bool CanEmbed(RemoteDevice Device) {
    final View = Model.View!;
    final Name = _PeerName(View);
    return Windowed &&
        View.Ready &&
        !View.Hosting &&
        !View.Adding &&
        View.Approval == null &&
        Model.Issue('session') == null &&
        Name.isNotEmpty &&
        Device.Name == Name &&
        View.DesktopDevices.where((Item) => Item.Name == Name).length == 1;
  }

  SessionArea OnDeviceCover() => SessionArea(
    Model,
    Windowed: Windowed,
    OpenFiles: OpenFiles,
    Fingerprint: Fingerprint,
    OnCover: true,
  );

  @override
  Widget build(BuildContext Context) {
    final View = Model.View!;
    final Approval = View.Approval;
    if (!View.Active && !View.Adding && Approval == null)
      return const SizedBox.shrink();
    final Name = View.PairedDevice;
    final Peer = _PeerName(View);
    final ThemeValue = Theme.of(Context);
    final Title = View.Adding
        ? (Name != null && Name.isNotEmpty
              ? '等待 $Name 确认配对'
              : View.ErrorCode == 'pairing-confirmation'
              ? '等待对方确认配对'
              : '正在添加设备')
        : switch (View.Phase) {
            'authenticating' => '正在验证设备',
            'confirmation' => View.Hosting ? '等待本机确认' : '等待对方确认',
            'negotiating' => '正在建立远控连接',
            'reconnecting' => '正在重新连接',
            'streaming' when View.WirelessDisplay && View.Hosting => '无线副屏已连接',
            'streaming' when View.FilesOnly => '文件会话已连接',
            'streaming' when View.ViewOnly => '对方正在查看本机画面',
            'streaming' => View.Hosting ? '对方正在控制本机' : '正在远控',
            _ => '正在连接',
          };
    final Cancel =
        View.Adding ||
        (View.SupportsEvents && !View.Hosting && View.Phase != 'streaming');
    final Compact = Windowed && View.Ready && !View.Adding && Approval == null;
    final Content = Column(
      crossAxisAlignment: CrossAxisAlignment.stretch,
      children: [
        if (Approval != null) ...[
          Row(
            crossAxisAlignment: CrossAxisAlignment.start,
            children: [
              const WorkspaceGlyph(WorkspaceSymbols.ShieldCheck),
              const SizedBox(width: 11),
              Expanded(
                child: Semantics(
                  container: true,
                  liveRegion: true,
                  child: Column(
                    crossAxisAlignment: CrossAxisAlignment.start,
                    children: [
                      Text(
                        Approval['pairing'] == true
                            ? '允许 ${Approval['name']} 配对？'
                            : Approval['filesOnly'] == true
                            ? '允许 ${Approval['name']} 与本机收发文件？'
                            : Approval['viewOnly'] == true
                            ? '允许 ${Approval['name']} 查看本机画面？'
                            : Approval['terminalOnly'] == true
                            ? '允许 ${Approval['name']} 操作 PowerShell？'
                            : '允许 ${Approval['name']} 控制本机？',
                        style: ThemeValue.textTheme.titleMedium?.copyWith(
                          fontWeight: FontWeight.w400,
                        ),
                      ),
                      Text(
                        Approval['pairing'] == true
                            ? '确认是你的设备后，才允许配对。'
                            : Approval['filesOnly'] == true
                            ? '双方逐个确认文件及保存位置。'
                            : Approval['viewOnly'] == true
                            ? '仅共享画面，键鼠由本机用户操作。'
                            : Approval['terminalOnly'] == true
                            ? '允许后，对方可以用当前登录用户的权限运行命令。在本机接收页可随时结束。'
                                  '${(Approval['directory'] as String? ?? '').isEmpty ? '' : '\n项目目录：${Approval['directory']}'}'
                            : Approval['assistance'] == true
                            ? '仅允许本次协助。结束后，对方需重新请求。'
                            : '允许后，对方可以查看并操作本机桌面。',
                        style: ThemeValue.textTheme.bodySmall?.copyWith(
                          color: ThemeValue.colorScheme.onSurfaceVariant,
                        ),
                      ),
                    ],
                  ),
                ),
              ),
            ],
          ),
          const SizedBox(height: 10),
          Wrap(
            spacing: 8,
            runSpacing: 4,
            children: [
              FilledButton(
                onPressed: Model.Busy('approval')
                    ? null
                    : () => Model.Run('approval', 'confirm', {
                        'id': Approval['id'],
                        'allow': true,
                      }),
                child: Text(
                  Approval['pairing'] == true
                      ? '允许配对'
                      : Approval['filesOnly'] == true
                      ? '允许收发文件'
                      : Approval['terminalOnly'] == true
                      ? '允许访问终端'
                      : Approval['viewOnly'] == true
                      ? '允许查看'
                      : '允许本次远控',
                ),
              ),
              OutlinedButton(
                onPressed: Model.Busy('approval')
                    ? null
                    : () => Model.Run('approval', 'confirm', {
                        'id': Approval['id'],
                        'allow': false,
                      }),
                child: const Text('拒绝'),
              ),
              TextButton(
                onPressed: () => Fingerprint(Approval['fingerprint'] as String),
                child: const Text('核对证书'),
              ),
            ],
          ),
          CommandIssue(Model, 'approval'),
          if (View.Adding || View.Active) const Divider(height: 17),
        ],
        if (View.Adding || View.Active) ...[
          if (Compact)
            _SessionStrip(
              Model: Model,
              Title: OnCover || Peer.isEmpty ? Title : '$Title · $Peer',
              OnCover: OnCover,
              OpenFiles: OpenFiles,
            )
          else
            Row(
              children: [
                WorkspaceGlyph(
                  View.Hosting
                      ? WorkspaceSymbols.ArrowDownLeft
                      : WorkspaceSymbols.Monitor,
                  SizeValue: 32,
                ),
                const SizedBox(width: 10),
                Expanded(
                  child: Semantics(
                    liveRegion: true,
                    child: Text(
                      View.Adding || Peer.isEmpty ? Title : '$Title · $Peer',
                      style: ThemeValue.textTheme.titleMedium?.copyWith(
                        fontWeight: FontWeight.w400,
                      ),
                    ),
                  ),
                ),
                TextButton(
                  onPressed: Model.Busy('session')
                      ? null
                      : () => Model.Run(
                          'session',
                          Cancel ? 'cancelConnect' : 'disconnect',
                        ),
                  child: Text(
                    View.Adding
                        ? '取消配对'
                        : Cancel
                        ? '取消连接'
                        : '断开',
                  ),
                ),
              ],
            ),
          CommandIssue(Model, 'session'),
          if (!OnCover &&
              View.Ready &&
              (View.FileEnabled || View.File.Stage != 'idle'))
            if (View.File.Offered || (Windowed && View.File.Stage != 'idle'))
              Padding(
                padding: const EdgeInsets.only(top: 8),
                child: Column(
                  crossAxisAlignment: CrossAxisAlignment.stretch,
                  children: [
                    if (Compact) const Divider(height: 12),
                    FileControls(
                      Model,
                      View.Generation,
                      InlineTransfer: Windowed,
                    ),
                  ],
                ),
              )
            else if (!Compact)
              ListTile(
                contentPadding: EdgeInsets.zero,
                dense: true,
                leading: const WorkspaceGlyph(
                  WorkspaceSymbols.Folder,
                  SizeValue: 32,
                ),
                title: const Text('文件传输'),
                subtitle: View.File.Stage == 'idle'
                    ? null
                    : Text('${_FileStatus(View.File)} · ${View.File.Name}'),
                trailing: const Icon(WorkspaceSymbols.ChevronRight),
                onTap: OpenFiles,
              ),
        ],
        if (!Windowed) const Divider(height: 16),
      ],
    );
    if (!Windowed) return Content;
    if (OnCover)
      return Material(type: MaterialType.transparency, child: Content);
    final T = FluentTokens.FromContext(Context);
    return Padding(
      padding: const EdgeInsets.only(bottom: 12),
      child: WinUiSurface(
        Background: Approval != null ? T.AccentSubtle : T.CardBg,
        BorderColor: Approval != null ? T.AccentBorder : T.CardStroke,
        Elevated: Approval != null,
        PaddingValue: Compact
            ? const EdgeInsets.fromLTRB(14, 8, 10, 8)
            : const EdgeInsets.all(14),
        Child: Material(type: MaterialType.transparency, child: Content),
      ),
    );
  }
}

class _SessionStrip extends StatelessWidget {
  const _SessionStrip({
    required this.Model,
    required this.Title,
    required this.OnCover,
    required this.OpenFiles,
  });

  final WorkspaceController Model;
  final String Title;
  final bool OnCover;
  final VoidCallback OpenFiles;

  @override
  Widget build(BuildContext Context) {
    final T = FluentTokens.FromContext(Context);
    final View = Model.View!;
    final File = View.File;
    final Summary = Row(
      children: [
        if (OnCover)
          Container(
            width: 7,
            height: 7,
            margin: const EdgeInsets.all(5),
            decoration: const BoxDecoration(
              shape: BoxShape.circle,
              color: Color(0xff67f1c0),
              boxShadow: [BoxShadow(color: Color(0x3367f1c0), spreadRadius: 4)],
            ),
          )
        else
          Icon(
            View.FilesOnly
                ? WorkspaceSymbols.Folder
                : View.Hosting
                ? WorkspaceSymbols.ArrowDownLeft
                : WorkspaceSymbols.Monitor,
            size: 18,
            color: T.Accent,
          ),
        const SizedBox(width: 10),
        Expanded(
          child: Semantics(
            liveRegion: true,
            child: Tooltip(
              message: Title,
              excludeFromSemantics: true,
              child: Text(
                Title,
                maxLines: 1,
                overflow: TextOverflow.ellipsis,
                style: TextStyle(
                  color: OnCover ? Colors.white : T.Ink,
                  fontSize: 14,
                  fontWeight: FontWeight.w600,
                ),
              ),
            ),
          ),
        ),
      ],
    );
    Widget Action(
      String Label,
      IconData Glyph,
      VoidCallback? Press, {
      bool Exit = false,
    }) {
      if (!OnCover)
        return WinUiButton(
          Label: Label,
          OnPressed: Press,
          Compact: true,
          Subtle: !Exit,
          Danger: Exit,
        );
      return TextButton.icon(
        style: TextButton.styleFrom(
          minimumSize: const Size(0, 34),
          padding: const EdgeInsets.symmetric(horizontal: 14, vertical: 9),
          foregroundColor: Exit ? Colors.white : const Color(0xff152340),
          backgroundColor: Exit ? const Color(0x33242c4b) : Colors.white,
          overlayColor: Exit ? const Color(0xffff7474) : T.Accent,
          shape: RoundedRectangleBorder(
            borderRadius: BorderRadius.circular(6),
            side: Exit
                ? const BorderSide(color: Colors.white38)
                : BorderSide.none,
          ),
        ),
        icon: Icon(Glyph, size: 16),
        label: Text(Label),
        onPressed: Press,
      );
    }

    final Actions = Wrap(
      alignment: WrapAlignment.end,
      spacing: 10,
      runSpacing: 4,
      children: [
        if (!File.Offered && (View.FileEnabled || File.Stage != 'idle'))
          Action('文件传输', WorkspaceSymbols.FolderOpen, OpenFiles),
        Action(
          '断开',
          WorkspaceSymbols.Power,
          Model.Busy('session')
              ? null
              : () => Model.Run('session', 'disconnect'),
          Exit: true,
        ),
      ],
    );
    return LayoutBuilder(
      builder: (Context, Bounds) {
        if (Bounds.maxWidth < 360 * MediaQuery.textScalerOf(Context).scale(1)) {
          return Column(
            crossAxisAlignment: CrossAxisAlignment.stretch,
            children: [Summary, const SizedBox(height: 8), Actions],
          );
        }
        return Row(
          children: [
            Expanded(child: Summary),
            const SizedBox(width: 8),
            Actions,
          ],
        );
      },
    );
  }
}

String _FileStatus(WorkspaceFile File) => switch (File.Stage) {
  'queued' => '正在准备发送',
  'awaitingPeer' => '等待对方接收',
  'incoming' => '收到文件',
  'sending' => '正在发送',
  'receiving' => '正在接收',
  'complete' => '传输完成',
  'declined' => '文件已拒绝',
  'cancelled' => '传输已取消',
  'failed' => '传输失败',
  _ => '等待传输',
};

String _Bytes(int Count) {
  if (Count < 1024) return '$Count B';
  if (Count < 1024 * 1024) return '${(Count / 1024).toStringAsFixed(1)} KiB';
  if (Count < 1024 * 1024 * 1024)
    return '${(Count / (1024 * 1024)).toStringAsFixed(1)} MiB';
  return '${(Count / (1024 * 1024 * 1024)).toStringAsFixed(1)} GiB';
}

class FileTransferDialog extends StatelessWidget {
  const FileTransferDialog(this.Model, this.Generation, {super.key});

  final WorkspaceController Model;
  final int Generation;

  @override
  Widget build(BuildContext Context) {
    final Peer = _PeerName(Model.View!);
    return WorkspaceDialog(
      Title: '会话文件传输',
      Description: Peer.isEmpty ? null : '与 $Peer 传输文件',
      IconValue: WorkspaceSymbols.Folder,
      Content: FileControls(Model, Generation),
      Actions: [
        TextButton(
          onPressed: () => Navigator.pop(Context),
          child: const Text('关闭'),
        ),
      ],
    );
  }
}

class FileControls extends StatelessWidget {
  const FileControls(
    this.Model,
    this.Generation, {
    super.key,
    this.InlineTransfer = false,
  });
  final bool InlineTransfer;
  final WorkspaceController Model;
  final int Generation;

  @override
  Widget build(BuildContext Context) => ListenableBuilder(
    listenable: Model,
    builder: (_, _) {
      final View = Model.View!;
      if (!View.Ready || View.Generation != Generation) {
        return const InlineNotice('本次会话已结束或正在重新连接。');
      }
      final File = View.File;
      if (InlineTransfer && File.Stage == 'idle')
        return const SizedBox.shrink();
      final Busy = Model.Busy('file');
      final Available = View.FileEnabled && !Busy;
      final Id = File.Id;
      void Act(String Method, {bool? Allow}) {
        final Current = Model.View!;
        if (!Current.Ready ||
            Current.Generation != Generation ||
            !Current.FileEnabled)
          return;
        if (Method == 'sendFile' && !Current.File.CanSend) return;
        if (Method != 'sendFile' &&
            (Current.File.Id != Id ||
                (Method == 'receiveFile'
                    ? !Current.File.Offered
                    : !Current.File.Cancellable)))
          return;
        Model.Run('file', Method, {
          'generation': Generation,
          if (Method != 'sendFile') 'id': Id,
          if (Allow != null) 'allow': Allow,
        });
      }

      return Column(
        crossAxisAlignment: CrossAxisAlignment.stretch,
        mainAxisSize: MainAxisSize.min,
        children: [
          if (InlineTransfer)
            _WorkspaceTransferRow(
              File: File,
              Decide: Available && File.Offered && Id > 0
                  ? (Allow) => Act('receiveFile', Allow: Allow)
                  : null,
              Cancel: Available && File.Cancellable && Id > 0
                  ? () => Act('cancelFile')
                  : null,
            )
          else
            _TransferCard(File: File, Available: View.FileEnabled),
          if (File.Message.isNotEmpty)
            InlineNotice(File.Message, Error: File.Stage == 'failed'),
          if (!InlineTransfer) ...[
            const SizedBox(height: 10),
            Wrap(
              spacing: 8,
              runSpacing: 4,
              children: [
                if (File.Offered) ...[
                  FilledButton(
                    onPressed: Available && Id > 0
                        ? () => Act('receiveFile', Allow: true)
                        : null,
                    child: const Text('接收文件'),
                  ),
                  OutlinedButton(
                    onPressed: Available && Id > 0
                        ? () => Act('receiveFile', Allow: false)
                        : null,
                    child: const Text('拒绝文件'),
                  ),
                ] else if (File.Cancellable)
                  OutlinedButton(
                    onPressed: Available && Id > 0
                        ? () => Act('cancelFile')
                        : null,
                    child: const Text('取消传输'),
                  )
                else
                  FilledButton.icon(
                    onPressed: Available && File.CanSend
                        ? () => Act('sendFile')
                        : null,
                    icon: const Icon(WorkspaceSymbols.FileUp, size: 18),
                    label: const Text('发送文件'),
                  ),
              ],
            ),
          ],
          if (Busy && !File.Moving)
            const Padding(
              padding: EdgeInsets.only(top: 8),
              child: LinearProgressIndicator(semanticsLabel: '正在处理文件请求'),
            ),
          CommandIssue(Model, 'file'),
        ],
      );
    },
  );
}

/// 进度来自原生传输快照，等待确认时只显示文件信息和决定按钮。
class _WorkspaceTransferRow extends StatelessWidget {
  const _WorkspaceTransferRow({
    required this.File,
    required this.Decide,
    required this.Cancel,
  });
  final WorkspaceFile File;
  final ValueChanged<bool>? Decide;
  final VoidCallback? Cancel;

  @override
  Widget build(BuildContext Context) {
    final T = FluentTokens.FromContext(Context);
    final ThemeValue = Theme.of(Context).textTheme;
    final Secondary = ThemeValue.bodySmall?.copyWith(
      color: T.InkSecondary,
      fontFeatures: const [FontFeature.tabularFigures()],
    );
    final Moving = File.Moving;
    final Choose = Decide;
    final Actions = Wrap(
      alignment: WrapAlignment.end,
      spacing: 8,
      runSpacing: 6,
      children: [
        if (File.Offered) ...[
          WinUiButton(
            Label: '接收文件',
            Accent: true,
            Compact: true,
            OnPressed: Choose == null ? null : () => Choose(true),
          ),
          WinUiButton(
            Label: '拒绝文件',
            Compact: true,
            OnPressed: Choose == null ? null : () => Choose(false),
          ),
        ] else if (File.Cancellable)
          WinUiButton(Label: '取消传输', Compact: true, OnPressed: Cancel),
      ],
    );
    final Info = Row(
      children: [
        Icon(
          File.Offered || File.Stage == 'receiving'
              ? WorkspaceSymbols.FileDown
              : File.Cancellable
              ? WorkspaceSymbols.FileUp
              : WorkspaceSymbols.File,
          size: 18,
          color: T.Accent,
        ),
        const SizedBox(width: 12),
        Expanded(
          child: Column(
            crossAxisAlignment: CrossAxisAlignment.stretch,
            mainAxisSize: MainAxisSize.min,
            children: [
              Row(
                children: [
                  Flexible(
                    flex: 3,
                    child: Tooltip(
                      message: File.Name,
                      excludeFromSemantics: true,
                      child: Text(
                        File.Name,
                        maxLines: 1,
                        overflow: TextOverflow.ellipsis,
                        style: ThemeValue.bodyMedium?.copyWith(
                          color: T.Ink,
                          fontWeight: FontWeight.w400,
                        ),
                      ),
                    ),
                  ),
                  const SizedBox(width: 12),
                  Flexible(
                    flex: 2,
                    child: Text(
                      Moving
                          ? '${_Bytes(File.Completed)} / ${_Bytes(File.SizeValue)}'
                          : _Bytes(File.SizeValue),
                      style: Secondary,
                    ),
                  ),
                ],
              ),
              if (Moving) ...[
                const SizedBox(height: 4),
                _TransferProgress(File: File),
              ] else if (!File.Offered)
                Text(_FileStatus(File), style: Secondary),
            ],
          ),
        ),
      ],
    );
    if (!File.Cancellable && !File.Offered) return Info;
    return LayoutBuilder(
      builder: (Context, Bounds) {
        final Narrow =
            Bounds.maxWidth < 460 * MediaQuery.textScalerOf(Context).scale(1);
        if (Narrow) {
          return Column(
            crossAxisAlignment: CrossAxisAlignment.stretch,
            children: [Info, const SizedBox(height: 10), Actions],
          );
        }
        return Row(
          children: [
            Expanded(child: Info),
            const SizedBox(width: 16),
            Actions,
          ],
        );
      },
    );
  }
}

class _TransferProgress extends StatelessWidget {
  const _TransferProgress({required this.File});
  final WorkspaceFile File;

  @override
  Widget build(BuildContext Context) {
    final Fraction = File.SizeValue > 0
        ? (File.Completed / File.SizeValue).clamp(0.0, 1.0)
        : null;
    return Row(
      children: [
        Expanded(
          child: ClipRRect(
            borderRadius: BorderRadius.circular(2),
            child: LinearProgressIndicator(
              value: Fraction,
              minHeight: 4,
              semanticsLabel: File.Incoming ? '接收进度' : '发送进度',
            ),
          ),
        ),
        if (Fraction != null) ...[
          const SizedBox(width: 10),
          Text(
            '${(Fraction * 100).round().clamp(0, Fraction == 1 ? 100 : 99)}%',
            style: Theme.of(Context).textTheme.bodySmall?.copyWith(
              fontFeatures: const [FontFeature.tabularFigures()],
            ),
          ),
        ],
      ],
    );
  }
}

class _TransferCard extends StatelessWidget {
  const _TransferCard({required this.File, required this.Available});

  final WorkspaceFile File;
  final bool Available;

  @override
  Widget build(BuildContext Context) {
    final ThemeValue = Theme.of(Context);
    final ColorsValue = ThemeValue.colorScheme;
    final Small = ThemeValue.textTheme.bodySmall?.copyWith(
      color: ColorsValue.onSurfaceVariant,
    );
    final Idle = File.Stage == 'idle';
    final Detail = switch (File.Stage) {
      'idle' => Available ? '由对方确认后开始传输。' : '本次会话的文件通道尚未就绪。',
      'incoming' => _Bytes(File.SizeValue),
      _ when File.Moving =>
        '${_Bytes(File.Completed)} / ${_Bytes(File.SizeValue)}',
      _ => '${File.Incoming ? '接收' : '发送'} · ${_Bytes(File.SizeValue)}',
    };
    return DecoratedBox(
      decoration: WorkspacePanel(
        Context,
      ).copyWith(color: ColorsValue.surfaceContainerHigh),
      child: Padding(
        padding: const EdgeInsets.all(12),
        child: Column(
          crossAxisAlignment: CrossAxisAlignment.stretch,
          children: [
            Row(
              crossAxisAlignment: CrossAxisAlignment.start,
              children: [
                WorkspaceGlyph(
                  Idle
                      ? WorkspaceSymbols.Folder
                      : File.Incoming
                      ? WorkspaceSymbols.FileDown
                      : WorkspaceSymbols.FileUp,
                  SizeValue: 34,
                ),
                const SizedBox(width: 10),
                Expanded(
                  child: Column(
                    crossAxisAlignment: CrossAxisAlignment.start,
                    children: [
                      if (!Idle)
                        Semantics(
                          liveRegion: true,
                          child: Text(
                            _FileStatus(File),
                            style: Small?.copyWith(color: ColorsValue.primary),
                          ),
                        ),
                      Tooltip(
                        message: Idle ? '' : File.Name,
                        child: Text(
                          Idle ? '选择要发送的文件' : File.Name,
                          maxLines: 2,
                          overflow: TextOverflow.ellipsis,
                          style: ThemeValue.textTheme.bodyMedium,
                        ),
                      ),
                      Text(Detail, style: Small),
                    ],
                  ),
                ),
              ],
            ),
            if (File.Moving) ...[
              const SizedBox(height: 12),
              _TransferProgress(File: File),
            ],
          ],
        ),
      ),
    );
  }
}
