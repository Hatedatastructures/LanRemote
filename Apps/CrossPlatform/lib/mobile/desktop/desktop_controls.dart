part of 'desktop_page.dart';

enum _ControlGroup {
  Input('操作'),
  Picture('画面'),
  Sound('声音'),
  Safety('安全'),
  Tools('工具');

  const _ControlGroup(this.Label);
  final String Label;
}

extension _DesktopControls on _MobileDesktopPageState {
  void _StartAnnotation() {
    if (!_Viewing || _ChangingMode || _Pip) return;
    _SetState(() {
      _Annotating = true;
    });
  }

  void _Notice(String Message) {
    if (!mounted || _Exiting) return;
    ScaffoldMessenger.of(context)
      ..hideCurrentSnackBar()
      ..showSnackBar(
        SnackBar(content: Text(Message), duration: const Duration(seconds: 2)),
      );
  }

  // 协议只看会话不允许在本地切换为控制。普通会话的只看状态跨自动重连保留。
  Future<bool> _SetWatching(bool Value) async {
    if (_ChangingMode || _Background || _Exiting) return false;
    if (_Viewing == Value) return true;
    if (widget.ViewOnly || !_Ready || _Exiting || _ToolOpen || _Pip)
      return false;
    final Epoch = _Epoch;
    final Version = ++_InputVersion;
    _ReleaseNativeInput();
    _InlineController.clear();
    FocusManager.instance.primaryFocus?.unfocus();
    _SetState(() {
      _ChangingMode = true;
      _Watching = true;
      _InlineIme = false;
      _MicMuted = true;
      _GyroAim = false;
    });
    try {
      if (_UsingNative) {
        NativeDesktopBridge.SetGyroAim(false);
        NativeDesktopBridge.SetMicEnabled(false);
      } else if (_WebMounted) {
        await _Web.runJavaScript(
          'ExitGame(); ReleaseInput(); EnableInput(false)',
        );
      }
      await AudioNativeBridge.SetMicMuted(true);
      if (!mounted || _Exiting || _Epoch != Epoch || _InputVersion != Version)
        return false;
      if (!Value && !_UsingNative && _WebMounted) {
        final Game = _Game;
        await _Web.runJavaScript(
          'ReleaseInput(); PointerMode($_Trackpad); EnableInput(true);'
          '${Game == null ? '' : 'StartGame(${jsonEncode(Game.ToJson())},$_EditGame);'}',
        );
      }
      if (!mounted || _Exiting || _Epoch != Epoch || Version != _InputVersion)
        return false;
      _SetState(() => _Watching = Value);
      HapticCue.Toggle(Value);
      return true;
    } catch (_) {
      if (mounted && !_Exiting && _Epoch == Epoch) {
        _Pause('切换失败，已暂停输入。请重新连接。', KeepFailed: true);
      }
      return false;
    } finally {
      if (mounted) _SetState(() => _ChangingMode = false);
    }
  }

  void _OnPipChanged(bool Enabled) {
    if (!mounted || _Exiting || !_Pip || Enabled) return;
    _SetState(() => _Pip = Enabled);
    if (!Enabled &&
        WidgetsBinding.instance.lifecycleState == AppLifecycleState.paused) {
      _Background = true;
      _Pause('小窗已关闭。');
    }
  }

  Future<void> _EnterMiniWindow() async {
    if (_Pip ||
        _ChangingMode ||
        _ToolOpen ||
        !_VideoLive ||
        !Platform.isAndroid)
      return;
    final WasWatching = _Viewing;
    if (!await _SetWatching(true) || !mounted || _Exiting || _Background)
      return;
    _SetState(() {
      _Pip = true;
      _InlineIme = false;
    });
    await WidgetsBinding.instance.endOfFrame;
    if (!mounted || _Exiting || _Background || !_VideoLive) {
      if (mounted) _SetState(() => _Pip = false);
      return;
    }
    final Opened = await DisplayModeBridge.EnterSessionPip();
    if (!mounted || _Exiting || Opened) return;
    _SetState(() => _Pip = false);
    if (!WasWatching) await _SetWatching(false);
    _Notice('无法进入小窗，请检查系统画中画权限。');
  }

  void _ChoosePointer(bool Trackpad) {
    if (!_CanInput || _Trackpad == Trackpad) return;
    _ReleaseNativeInput();
    _SetState(() => _Trackpad = Trackpad);
    if (!_UsingNative && _WebMounted) {
      unawaited(_Web.runJavaScript('PointerMode($_Trackpad)'));
    }
    HapticCue.Detent();
    unawaited(_SaveViewport());
  }

  void _HideKeyboard() {
    FocusManager.instance.primaryFocus?.unfocus();
    _SetState(() => _InlineIme = false);
  }

  Future<void> _OpenSessionTool({required bool Files}) async {
    if (!_CanInput) return;
    final Flag = Files ? 1 : 2;
    if (((widget.Capabilities ?? Flag) & Flag) == 0) {
      _Notice('当前电脑未提供此功能。');
      return;
    }
    final WasMicOn = !_MicMuted;
    _ReleaseNativeInput();
    ++_InputVersion;
    _SetState(() {
      _ToolOpen = true;
      _InlineIme = false;
    });
    try {
      if (_UsingNative) {
        NativeDesktopBridge.SetGyroAim(false);
        _GyroAim = false;
        NativeDesktopBridge.SetMicEnabled(false);
      } else if (_WebMounted) {
        await _Web.runJavaScript('ReleaseInput(); EnableInput(false)');
      }
      if (WasMicOn) {
        await AudioNativeBridge.SetMicMuted(true);
        _MicMuted = true;
      }
      if (!mounted || _Exiting || _Background) return;
      await Navigator.of(context).push<void>(
        MaterialPageRoute<void>(
          builder: (_) => Files
              ? MobileFilesPage(
                  widget.Peer,
                  widget.Identity,
                  Tasks: widget.Tasks,
                  Queue: widget.Transfers,
                )
              : TerminalsPage(
                  widget.Peer,
                  widget.Identity,
                  Tasks: widget.Tasks,
                ),
        ),
      );
    } on PlatformException {
      if (mounted) _Pause('工具切换失败，已暂停桌面输入。', KeepFailed: true);
    } finally {
      if (mounted) {
        _SetState(() => _ToolOpen = false);
        if (_CanInput && !_UsingNative && _WebMounted) {
          try {
            await _Web.runJavaScript('ReleaseInput(); EnableInput(true)');
          } on PlatformException {
            if (mounted) _Pause('无法恢复桌面输入。', KeepFailed: true);
          }
        }
      }
    }
  }

  Widget _ViewingBadge(BuildContext Context) => Positioned(
    top:
        MediaQuery.paddingOf(Context).top +
        (_ShowPerfHud && !_DetailedHud ? 52 : 10),
    right: MediaQuery.paddingOf(Context).right + 68,
    left: MediaQuery.paddingOf(Context).left + (_ShowPerfHud ? 100 : 12),
    child: Align(
      alignment: Alignment.topRight,
      child: FittedBox(
        fit: BoxFit.scaleDown,
        child: Material(
          color: _Colors.Floating,
          borderRadius: BorderRadius.circular(25),
          child: InkWell(
            borderRadius: BorderRadius.circular(25),
            onTap: widget.ViewOnly || _ChangingMode
                ? null
                : () => unawaited(_SetWatching(false)),
            child: Padding(
              padding: const EdgeInsets.symmetric(horizontal: 14, vertical: 11),
              child: Row(
                mainAxisSize: MainAxisSize.min,
                children: [
                  Icon(
                    Icons.visibility_outlined,
                    size: 18,
                    color: _Colors.Accent,
                  ),
                  const SizedBox(width: 7),
                  Text(
                    _ChangingMode
                        ? '正在切换…'
                        : widget.ViewOnly
                        ? '仅观看'
                        : '仅观看   ·   恢复控制',
                    style: TextStyle(color: _Colors.Ink, fontSize: 13),
                  ),
                ],
              ),
            ),
          ),
        ),
      ),
    ),
  );
}
