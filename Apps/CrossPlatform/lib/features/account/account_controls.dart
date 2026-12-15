import 'package:flutter/foundation.dart'
    show TargetPlatform, defaultTargetPlatform;
import 'package:material_ui/material_ui.dart';

import '../../winui3_controls.dart';
import '../../workspace_controller.dart';
import '../../workspace_widgets.dart';

class AccountControls extends StatelessWidget {
  const AccountControls(
    this.Model, {
    super.key,
    required this.SignIn,
    required this.Configure,
  });

  final WorkspaceController Model;
  final VoidCallback SignIn, Configure;

  @override
  Widget build(BuildContext Context) {
    final View = Model.View!;
    final Account = View.Account!;
    final User = Account['user'] as String? ?? '';
    final Busy = Account['busy'] == true || Model.Busy('account');
    final Status = Account['status'] as String? ?? '';
    final HubEnabled =
        View.Hub['enabled'] == true && View.Network?.RouteMode != 'lan';
    final Online = Account['online'] == true;
    final Description = Busy
        ? '正在与服务同步'
        : User.isEmpty
        ? (HubEnabled
              ? '登录后，同账号设备局域网免中继直连，公网可经中继/P2P连接'
              : '登录后，同局域网登录相同账号即可离线自动发现并免确认直连')
        : HubEnabled
        ? (Online ? '同账号设备支持局域网离线直连与公网免确认连接' : '同账号局域网自动发现已启用，中继同步中')
        : '同账号局域网离线发现已启用，同一局域网免中继直连';
    if (defaultTargetPlatform == TargetPlatform.windows) {
      final T = FluentTokens.FromContext(Context);
      return Column(
        crossAxisAlignment: CrossAxisAlignment.stretch,
        children: [
          WinUiSurface(
            Radius: 8,
            PaddingValue: const EdgeInsets.symmetric(
              horizontal: 18,
              vertical: 14,
            ),
            Child: Row(
              children: [
                Container(
                  width: 42,
                  height: 42,
                  decoration: BoxDecoration(
                    color: T.AccentSubtle,
                    shape: BoxShape.circle,
                  ),
                  child: Center(
                    child: User.isEmpty
                        ? Icon(WorkspaceSymbols.User, size: 20, color: T.Accent)
                        : Text(
                            User.characters.first.toUpperCase(),
                            style: TextStyle(
                              fontSize: 15,
                              fontWeight: FontWeight.w700,
                              color: T.Accent,
                            ),
                          ),
                  ),
                ),
                const SizedBox(width: 14),
                Expanded(
                  child: Column(
                    crossAxisAlignment: CrossAxisAlignment.start,
                    children: [
                      Wrap(
                        spacing: 8,
                        runSpacing: 4,
                        crossAxisAlignment: WrapCrossAlignment.center,
                        children: [
                          Text(
                            User.isEmpty
                                ? (HubEnabled ? '服务账号' : '局域网账号')
                                : User,
                            maxLines: 1,
                            overflow: TextOverflow.ellipsis,
                            style: TextStyle(
                              fontSize: 15,
                              fontWeight: FontWeight.w600,
                              color: T.Ink,
                            ),
                          ),
                          if (User.isNotEmpty)
                            WinUiStatusBadge(
                              Label: HubEnabled
                                  ? (Online ? '已同步' : '同步中')
                                  : '局域网直连',
                              Tone: Online || !HubEnabled
                                  ? WinUiBadgeTone.Success
                                  : WinUiBadgeTone.Accent,
                            ),
                        ],
                      ),
                      const SizedBox(height: 4),
                      Text(
                        Busy
                            ? '正在同步账号信息…'
                            : User.isEmpty
                            ? (HubEnabled
                                  ? '登录后自动同步同账号设备'
                                  : '登录后可在局域网内免确认连接同账号设备')
                            : HubEnabled
                            ? '同账号设备可通过局域网或公网连接'
                            : '已开启同账号设备免确认直连',
                        maxLines: 2,
                        overflow: TextOverflow.ellipsis,
                        style: TextStyle(fontSize: 12, color: T.InkSecondary),
                      ),
                    ],
                  ),
                ),
                const SizedBox(width: 14),
                if (User.isEmpty)
                  ConstrainedBox(
                    constraints: const BoxConstraints(minWidth: 76),
                    child: WinUiButton(
                      Label: '登录',
                      Accent: true,
                      OnPressed: Busy ? null : SignIn,
                    ),
                  )
                else
                  WinUiButton(
                    Label: '退出登录',
                    Subtle: true,
                    Compact: true,
                    OnPressed: Busy
                        ? null
                        : () => Model.Run('account', 'accountLogout'),
                  ),
              ],
            ),
          ),
          if (Status.isNotEmpty) ...[
            const SizedBox(height: 8),
            InlineNotice(Status, Error: true),
          ],
          CommandIssue(Model, 'account'),
        ],
      );
    }
    return Column(
      crossAxisAlignment: CrossAxisAlignment.start,
      children: [
        DecoratedBox(
          decoration: WorkspacePanel(Context),
          child: ListTile(
            minVerticalPadding: 14,
            leading: const WorkspaceGlyph(WorkspaceSymbols.User, SizeValue: 42),
            title: Text(
              User.isEmpty ? '账号' : User,
              style: const TextStyle(fontWeight: FontWeight.w400),
            ),
            subtitle: Text(Description),
            trailing: User.isEmpty
                ? OutlinedButton(
                    onPressed: Busy ? null : SignIn,
                    child: const Text('登录'),
                  )
                : TextButton(
                    onPressed: Busy
                        ? null
                        : () => Model.Run('account', 'accountLogout'),
                    child: const Text('退出登录'),
                  ),
          ),
        ),
        if (Status.isNotEmpty) InlineNotice(Status, Error: true),
        CommandIssue(Model, 'account'),
      ],
    );
  }
}
