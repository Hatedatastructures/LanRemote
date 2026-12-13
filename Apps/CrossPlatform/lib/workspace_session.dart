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
  });
  final WorkspaceController Model;
  final VoidCallback OpenFiles;
  final ValueChanged<String> Fingerprint;
  final bool Windowed;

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
            'streaming' when View.FilesOnly => '文件会话已连接',
            'streaming' when View.ViewOnly => '对方正在查看本机画面',
            'streaming' => View.Hosting ? '对方正在控制本机' : '正在远控',
            _ => '正在连接',
          };
    final Cancel =
        View.Adding ||
        (View.SupportsEvents && !View.Hosting && View.Phase != 'streaming');
    final Content = Column(
      crossAxisAlignment: CrossAxisAlignment.stretch,
      children: [
        if (Approval != null) ...[
          Row(
            crossAxisAlignment: CrossAxisAlignment.start,
            children: [
              const WorkspaceGlyph(Icons.verified_user_outlined),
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
                            : Approval['filesOnly'] == true ? '允许 ${Approval['name']} 与本机收发文件？'
                            : Approval['viewOnly'] == true ? '允许 ${Approval['name']} 查看本机画面？'
                            : Approval['terminalOnly'] == true ? '允许 ${Approval['name']} 操作 PowerShell？'
                            : '允许 ${Approval['name']} 控制本机？',
                        style: ThemeValue.textTheme.titleMedium?.copyWith(
                          fontWeight: FontWeight.w400,
                        ),
                      ),
                      Text(
                        Approval['pairing'] == true
                            ? '确认是你的设备后，才允许配对。'
                            : Approval['filesOnly'] == true ? '双方逐个确认文件及保存位置。'
                            : Approval['viewOnly'] == true ? '仅共享画面，键鼠由本机用户操作。'
                            : Approval['terminalOnly'] == true ? '允许后，对方可以用当前登录用户的权限运行命令。在本机接收页可随时结束。'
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
                child: Text(Approval['pairing'] == true ? '允许配对' :
                    Approval['filesOnly'] == true ? '允许收发文件' :
                    Approval['terminalOnly'] == true ? '允许访问终端' :
                    Approval['viewOnly'] == true ? '允许查看' : '允许本次远控'),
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
          Row(
            children: [
              WorkspaceGlyph(
                View.Hosting
                    ? Icons.call_received_rounded
                    : Icons.desktop_windows_outlined,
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
          if (View.Ready && (View.FileEnabled || View.File.Stage != 'idle'))
            if (View.File.Offered)
              Padding(
                padding: const EdgeInsets.only(top: 8),
                child: FileControls(Model, View.Generation),
              )
            else
              ListTile(
                contentPadding: EdgeInsets.zero,
                dense: true,
                leading: const WorkspaceGlyph(
                  Icons.folder_outlined,
                  SizeValue: 32,
                ),
                title: const Text('文件传输'),
                subtitle: View.File.Stage == 'idle'
                    ? null
                    : Text('${_FileStatus(View.File)} · ${View.File.Name}'),
                trailing: const Icon(Icons.chevron_right),
                onTap: OpenFiles,
              ),
        ],
        if (!Windowed) const Divider(height: 16),
      ],
    );
    if (!Windowed) return Content;
    final T = FluentTokens.FromContext(Context);
    final Highlight = Approval != null || View.Ready;
    return Padding(
      padding: const EdgeInsets.only(bottom: 12),
      child: WinUiSurface(
        Background: Approval != null
            ? T.AccentSubtle
            : View.Ready
            ? T.SuccessBg
            : T.CardBg,
        BorderColor: Approval != null
            ? T.AccentBorder
            : View.Ready
            ? T.SuccessStroke
            : T.CardStroke,
        Elevated: Highlight,
        PaddingValue: const EdgeInsets.all(14),
        Child: Material(type: MaterialType.transparency, child: Content),
      ),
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
      IconValue: Icons.folder_outlined,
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
  const FileControls(this.Model, this.Generation, {super.key});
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
          _TransferCard(File: File, Available: View.FileEnabled),
          if (File.Message.isNotEmpty)
            InlineNotice(File.Message, Error: File.Stage == 'failed'),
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
                  icon: const Icon(Icons.file_upload_outlined, size: 18),
                  label: const Text('发送文件'),
                ),
            ],
          ),
          if (Busy)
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
    final Fraction = File.SizeValue > 0
        ? (File.Completed / File.SizeValue).clamp(0.0, 1.0)
        : 0.0;
    final Detail = switch (File.Stage) {
      'idle' => Available ? '由对方确认后开始传输。' : '本次会话的文件通道尚未就绪。',
      'incoming' => '${_Bytes(File.SizeValue)} · 接收时选择保存位置',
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
                      ? Icons.folder_outlined
                      : File.Incoming
                      ? Icons.file_download_outlined
                      : Icons.file_upload_outlined,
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
                          style: ThemeValue.textTheme.titleMedium,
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
              Row(
                children: [
                  Expanded(
                    child: ClipRRect(
                      borderRadius: BorderRadius.circular(4),
                      child: LinearProgressIndicator(
                        value: Fraction,
                        minHeight: 6,
                        semanticsLabel: File.Incoming ? '接收进度' : '发送进度',
                      ),
                    ),
                  ),
                  const SizedBox(width: 10),
                  Text('${(Fraction * 100).round()}%', style: Small),
                ],
              ),
            ],
          ],
        ),
      ),
    );
  }
}
