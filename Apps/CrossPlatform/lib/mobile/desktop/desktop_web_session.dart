part of 'desktop_page.dart';

extension _DesktopWebSession on _MobileDesktopPageState {
  Future<void> _EnsureWebViewLoaded() async {
    if (_WebReady.isCompleted) return;
    if (!_WebMounted) {
      if (!mounted || _Exiting) throw const MobileIssue('会话已关闭。');
      final Web = _Web;
      _SetState(() => _WebMounted = true);
      await Web.setJavaScriptMode(JavaScriptMode.unrestricted);
      await Web.setBackgroundColor(_CanvasBg);
      if (Web.platform case final AndroidWebViewController AndroidWeb) {
        await AndroidWeb.setMediaPlaybackRequiresUserGesture(false);
      }
      await Web.setNavigationDelegate(
        NavigationDelegate(
          onNavigationRequest: (Request) {
            final UriValue = Uri.tryParse(Request.url);
            return UriValue?.scheme == 'file' &&
                    UriValue!.path.endsWith('/assets/desktop/index.html')
                ? NavigationDecision.navigate
                : NavigationDecision.prevent;
          },
        ),
      );
      if (!mounted || _Exiting) throw const MobileIssue('会话已关闭。');
      await Web.addJavaScriptChannel('DesktopUi', onMessageReceived: _Event);
      if (!mounted || _Exiting) {
        await Web.removeJavaScriptChannel('DesktopUi');
        throw const MobileIssue('会话已关闭。');
      }
      _WebChannelAttached = true;
      await Web.loadFlutterAsset('assets/desktop/index.html');
    }
    await _WebReady.future.timeout(const Duration(seconds: 6));
  }

  Future<void> _Load() async {
    unawaited(_LoadCachedBackdropIfMissing());
    // 网页初始化与偏好读取并行。原生直连仅在确实需要回退时创建 WebView。
    _ViewportReady = _RestoreViewport();
    if (_PreferNativeDirect) {
      await _StartAfterViewport();
      return;
    }
    try {
      await _EnsureWebViewLoaded();
    } catch (Error, Stack) {
      if (!mounted || _Exiting) return;
      debugPrint('MobileDesktop _Load error: $Error\n$Stack');
      _Report(ConnectionMessage(Error), Failed: true);
    }
  }

  Future<void> _StartAfterViewport() async {
    await _ViewportReady;
    if (!mounted || _Exiting || _Loaded) return;
    _Loaded = true;
    unawaited(_Connect());
  }

  Future<void> _RestoreViewport() async {
    try {
      final Raw = await _Store.Read('viewports');
      if (!mounted || _Exiting) return;
      final Stored = Raw == null
          ? null
          : (jsonDecode(Raw) as Map)[widget.Peer.Fingerprint] as Map?;
      _DocumentMode = Stored?['mode'] as String? ?? 'fit';
      _Zoom = (Stored?['zoom'] as num?)?.toDouble().clamp(0.5, 4) ?? 1;
      _Follow = Stored?['follow'] == true;
      if (Stored != null) {
        final SavedW = (Stored['width'] as num?)?.toInt();
        final SavedH = (Stored['height'] as num?)?.toInt();
        if (SavedW != null &&
            SavedH != null &&
            SavedW >= 640 &&
            SavedH >= 360) {
          _SelectedWidth = SavedW;
          _SelectedHeight = SavedH;
        }
        _MatchPhoneResolution =
            widget.ExtendSecondScreen || Stored['matchPhone'] == true;
        _VirtualDisplayMode =
            widget.ExtendSecondScreen || Stored['virtualDisplay'] == true;
        if (Stored['trackpad'] is bool) {
          _Trackpad = Stored['trackpad'] as bool;
        }
        final SavedFps = (Stored['targetFps'] as num?)?.toInt();
        if (SavedFps != null && SavedFps >= 30 && SavedFps <= 240) {
          _TargetFps = SavedFps;
        } else if (Stored['highRefresh'] is bool) {
          _TargetFps = (Stored['highRefresh'] as bool) ? 240 : 60;
        }
        final SavedBitrate = (Stored['bitrateKbps'] as num?)?.toInt();
        if (SavedBitrate != null &&
            (SavedBitrate == 0 ||
                (SavedBitrate >= 2000 && SavedBitrate <= 500000))) {
          _BitrateKbps = SavedBitrate;
        }
        if (Stored['perfFullFps'] is bool) {
          _PerfFullFps = Stored['perfFullFps'] as bool;
        }
        if (Stored['preferHevc'] is bool) {
          _PreferHevc = Stored['preferHevc'] as bool;
        }
        if (Stored['hostAudio'] is bool) {
          _HostAudioEnabled = Stored['hostAudio'] as bool;
        }
        if (Stored['syncClipboard'] is bool) {
          _ClipboardEnabled = Stored['syncClipboard'] as bool;
        }
        _ShowPerfHud = PerformanceHud.EnabledFor(Stored);
        _DetailedHud = Stored['detailedHud'] == true;
        _Preferred = _QualityForSize(_SelectedWidth, _SelectedHeight);
        _Quality = _Preferred;
      } else if (mounted) {
        // 首次连接默认匹配本机真实物理分辨率并请求主机虚拟屏（主机未安装驱动时由 AllowPhysicalFallback 无缝回退实体屏）
        final Phone = _PhoneMatchedResolution();
        _SelectedWidth = Phone.$1;
        _SelectedHeight = Phone.$2;
        _MatchPhoneResolution = true;
        _VirtualDisplayMode = true;
        _Preferred = _QualityForSize(_SelectedWidth, _SelectedHeight);
        _Quality = _Preferred;
      }
    } catch (_) {}
  }

  void _Event(JavaScriptMessage Event) {
    if (!mounted) return;
    final Data = jsonDecode(Event.message) as Map<String, dynamic>;
    if (Data['type'] == 'ready') {
      if (!_WebReady.isCompleted) {
        _WebReady.complete();
        if (!_Loaded) unawaited(_StartAfterViewport());
      }
      return;
    }
    _HandleStreamEvent(Data);
  }

  void _HandleStreamEvent(Map<String, dynamic> Data) {
    if (!mounted) return;
    if (_Exiting || Data['generation'] != _Epoch || _Active == null) return;
    final Value = Data['value'];
    switch (Data['type']) {
      case 'answer':
        if (Value is String && _Answer?.isCompleted == false) {
          _Answer!.complete(Value);
        }
      case 'error':
        debugPrint('MobileDesktop JS error: $Value');
        if (_Answer?.isCompleted == false) {
          _Answer!.completeError(
            MobileIssue(Value is String ? Value : '$Value'),
          );
        }
      case 'video':
        final VidW = Value is Map ? (Value['width'] as num?)?.toInt() ?? 0 : 0;
        final VidH = Value is Map ? (Value['height'] as num?)?.toInt() ?? 0 : 0;
        final BufW = Value is Map
            ? (Value['bufWidth'] as num?)?.toInt() ?? VidW
            : VidW;
        final BufH = Value is Map
            ? (Value['bufHeight'] as num?)?.toInt() ?? VidH
            : VidH;
        final CropL = Value is Map
            ? (Value['cropLeft'] as num?)?.toInt() ?? 0
            : 0;
        final CropT = Value is Map
            ? (Value['cropTop'] as num?)?.toInt() ?? 0
            : 0;
        final HandlesCrop = Value is Map
            ? (Value['handlesCrop'] as bool? ?? true)
            : true;
        final SizeChanged =
            VidW > 0 &&
            VidH > 0 &&
            (VidW != _NativeWidth ||
                VidH != _NativeHeight ||
                BufW != _NativeBufW ||
                BufH != _NativeBufH ||
                CropL != _NativeCropLeft ||
                CropT != _NativeCropTop ||
                HandlesCrop != _NativeHandlesCrop);
        if (!_VideoLive || SizeChanged) {
          _SetState(() {
            if (VidW > 0 && VidH > 0) {
              _NativeWidth = VidW;
              _NativeHeight = VidH;
              _NativeBufW = BufW >= VidW ? BufW : VidW;
              _NativeBufH = BufH >= VidH ? BufH : VidH;
              _NativeCropLeft = CropL;
              _NativeCropTop = CropT;
              _NativeHandlesCrop = HandlesCrop;
            }
            _VideoLive = true;
            _Failed = false;
          });
          _TouchHud();
        }
      case 'displayChanged':
        if (Value is Map) {
          final NewW = (Value['width'] as num?)?.toInt() ?? 0;
          final NewH = (Value['height'] as num?)?.toInt() ?? 0;
          final DispId = (Value['displayId'] as num?)?.toInt() ?? 0;
          _SetState(() {
            if (NewW >= 64 && NewH >= 64) {
              _NativeWidth = NewW;
              _NativeHeight = NewH;
            }
            if (DispId > 0) _ActiveDisplayId = DispId;
          });
        }
      case 'stats':
        if (Value is! Map) break;
        final StatW = (Value['width'] as num?)?.toInt() ?? 0;
        final StatH = (Value['height'] as num?)?.toInt() ?? 0;
        if (StatW > 0 &&
            StatH > 0 &&
            (StatW != _NativeWidth || StatH != _NativeHeight)) {
          _SetState(() {
            _NativeWidth = StatW;
            _NativeHeight = StatH;
          });
        }
        final Frames = (Value['frames'] as num?)?.toInt() ?? 0;
        if (Frames > 0 && !_VideoLive) {
          _SetState(() {
            _VideoLive = true;
            _Failed = false;
          });
          _TouchHud();
        }
        final Sample = DesktopTelemetry(Value, DateTime.now());
        if (Sample.Path != _Telemetry.value.Path) {
          _LossSequence = null;
          _PressureSamples = 0;
        }
        _Telemetry.value = Sample;
        final Sequence = Sample.Read('lossSequence')?.toInt();
        if (Sequence != null && Sequence == _LossSequence) break;
        _LossSequence = Sequence;
        final Loss = Sample.Read(
          Value.containsKey('residualLossPercent')
              ? 'residualLossPercent'
              : 'lossPercent',
        );
        _PressureSamples = Loss != null && Loss >= 5 ? _PressureSamples + 1 : 0;
        if (_PressureSamples >= 4 && !_ThermalLimit && _SelectedWidth > 1280) {
          _PressureSamples = 0;
          _SelectedWidth = 1280;
          _SelectedHeight = 720;
          _MatchPhoneResolution = false;
          _Quality = DesktopQuality.Balanced;
          _Pause('网络抖动，正在切换 1280 × 720…');
          _ScheduleRecovery();
        }
      case 'lost':
        debugPrint('MobileDesktop WebRTC lost: $Value');
        _Pause('媒体连接已中断，正在重连…');
        _ScheduleRecovery();
      case 'grab':
        if (_Ready) unawaited(HapticCue.Grab());
      case 'zoom':
        if (Value is num) {
          _Zoom = Value.toDouble().clamp(0.5, 4);
          unawaited(_SaveViewport());
        }
      case 'layout':
        if (_Game != null && _EditGame && Value is Map) {
          _Game!.Positions = Map<String, dynamic>.from(Value);
          unawaited(
            _Game!
                .Save(widget.Peer.Fingerprint)
                .catchError((Object _) => _Report('键位位置未保存。')),
          );
        }
    }
  }

  Future<Map?> _ReadConditions() async {
    try {
      return await _ConditionsChannel.invokeMapMethod('read');
    } catch (_) {
      return null;
    }
  }

  Future<bool> _AllowNetwork(int Epoch) async {
    final State = await _ReadConditions();
    if (!mounted || _Exiting || Epoch != _Epoch || _Background) return false;
    final Rate = State?['refreshRate'];
    if (Rate is int && Rate >= 60) {
      _DisplayRefreshRate = Rate.clamp(60, 240);
    }
    _Network = State?['network'] as String? ?? 'unknown';
    if (_Network != 'cellular') {
      _CellularApproved = false;
      return true;
    }
    if (_CellularApproved) return true;
    final Allow = await showDialog<bool>(
      context: context,
      builder: (C) => AlertDialog(
        title: const Text('使用蜂窝网络串流？'),
        content: Text('本次将使用移动流量连接 ${widget.Peer.Name}。'),
        actions: [
          TextButton(
            onPressed: () => Navigator.pop(C, false),
            child: const Text('取消'),
          ),
          FilledButton(
            onPressed: () => Navigator.pop(C, true),
            child: const Text('使用流量'),
          ),
        ],
      ),
    );
    if (!mounted || _Exiting || Epoch != _Epoch || _Background) return false;
    return _CellularApproved = Allow == true;
  }

  Future<void> _SampleConditions() async {
    if (_ReadingConditions || _Active == null || _Background) return;
    _ReadingConditions = true;
    final Epoch = _Epoch;
    try {
      final State = await _ReadConditions();
      if (!mounted || State == null || Epoch != _Epoch) return;
      final Net = State['network'] as String? ?? 'unknown';
      final Hot = State['hot'] == true;
      _Power = [
        Net,
        if (State['battery'] != null) '电量 ${State['battery']}%',
        if (Hot) '温控降档',
        if (State['saving'] == true) '省电模式',
      ].join(' · ');
      if (_CanSync) unawaited(_AutoSyncClipboard());
      if (Net == 'cellular' && _Network != 'cellular' && !_CellularApproved) {
        _Network = Net;
        _Pause('已切换到蜂窝网络。');
        unawaited(_Connect());
        return;
      }
      _Network = Net;
      if (Hot && !_ThermalLimit) {
        _ThermalLimit = true;
        _CoolSamples = 0;
        _Quality = DesktopQuality.Economy;
        _Pause('设备过热，正在自动降档…');
        _ScheduleRecovery();
      } else if (_ThermalLimit) {
        _CoolSamples = State['hot'] == false ? _CoolSamples + 1 : 0;
        if (_CoolSamples >= 6) {
          _ThermalLimit = false;
          _Quality = _Preferred;
          _Pause('温控已恢复，正在恢复画质…');
          _ScheduleRecovery();
        }
      }
    } finally {
      _ReadingConditions = false;
    }
  }

  Future<void> _GameMenu(String Action) async {
    if (!_CanInput) return;
    try {
      if (Action == 'exit') {
        if (!_UsingNative && _WebMounted) {
          await _Web.runJavaScript('ExitGame()');
        }
        _SetState(() {
          _Game = null;
          _EditGame = false;
        });
        return;
      }
      if (Action == 'choose') {
        final Profile = await PickGameLayout(context, widget.Peer.Fingerprint);
        if (!mounted || !_CanInput || Profile == null) return;
        await Profile.Save(widget.Peer.Fingerprint);
        if (!mounted) return;
        _SetState(() {
          _Game = Profile;
          _EditGame = false;
        });
      } else {
        _SetState(() => _EditGame = !_EditGame);
      }
      if (_CanInput && _Game != null && !_UsingNative && _WebMounted) {
        await _Web.runJavaScript(
          'StartGame(${jsonEncode(_Game!.ToJson())},$_EditGame)',
        );
      }
    } catch (_) {
      _Report('无法应用游戏键位。');
    }
  }

  void _ScheduleRecovery() {
    if (!mounted || _Background || _Retries >= 3) return;
    _Recovery?.cancel();
    _Recovery = Timer(Duration(milliseconds: 300 << _Retries++), () {
      if (mounted && !_Background) unawaited(_Connect());
    });
  }

  /// 只在允许输入时同步。模式切换后丢弃尚未返回的旧结果。
  Future<void> _AutoSyncClipboard({bool PreferLocal = false}) async {
    if (_ClipboardSyncing || !_CanSync || !mounted) return;
    final Version = _InputVersion;
    bool Current() => mounted && _CanSync && _InputVersion == Version;
    _ClipboardSyncing = true;
    try {
      final Local = (await Clipboard.getData(Clipboard.kTextPlain))?.text;
      if (!Current()) return;
      if (PreferLocal &&
          Local != null &&
          Local.isNotEmpty &&
          Local != _LastSyncedClipboard) {
        await ClipboardTransfer().Exchange(
          widget.Peer,
          widget.Identity,
          Local,
          (_) {},
        );
        _LastSyncedClipboard = Local;
        return;
      }
      final Remote = await ClipboardTransfer().Exchange(
        widget.Peer,
        widget.Identity,
        null,
        (_) {},
      );
      if (!Current()) return;
      if (Remote != null &&
          Remote.isNotEmpty &&
          Remote != _LastSyncedClipboard &&
          Remote != Local) {
        _LastSyncedClipboard = Remote;
        await Clipboard.setData(ClipboardData(text: Remote));
      } else if (Local != null &&
          Local.isNotEmpty &&
          Local != _LastSyncedClipboard) {
        await ClipboardTransfer().Exchange(
          widget.Peer,
          widget.Identity,
          Local,
          (_) {},
        );
        _LastSyncedClipboard = Local;
      }
    } catch (_) {
    } finally {
      _ClipboardSyncing = false;
    }
  }
}
