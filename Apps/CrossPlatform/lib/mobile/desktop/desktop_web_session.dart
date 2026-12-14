part of 'desktop_page.dart';

extension _DesktopWebSession on _MobileDesktopPageState {
  Future<void> _EnsureWebViewLoaded() async {
    if (_WebReady.isCompleted) return;
    if (!_WebInitializing) {
      _WebInitializing = true;
      if (mounted && !_WebMounted) {
        _SetState(() => _WebMounted = true);
      }
      await _Web.setJavaScriptMode(JavaScriptMode.unrestricted);
      await _Web.setBackgroundColor(_CanvasBg);
      if (_Web.platform case final AndroidWebViewController AndroidWeb) {
        await AndroidWeb.setMediaPlaybackRequiresUserGesture(false);
      }
      await _Web.setNavigationDelegate(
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
      await _Web.addJavaScriptChannel('DesktopUi', onMessageReceived: _Event);
      await _Web.loadFlutterAsset('assets/desktop/index.html');
    }
    await _WebReady.future.timeout(const Duration(seconds: 6));
  }

  Future<void> _Load() async {
    try {
      unawaited(_LoadCachedBackdropIfMissing());
      try {
        final Raw = await _Store.Read('viewports');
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
          if (Stored['perfFullBitrate'] is bool) {
            _PerfFullBitrate = Stored['perfFullBitrate'] as bool;
          }
          if (Stored['preferHevc'] is bool) {
            _PreferHevc = Stored['preferHevc'] as bool;
          }
          if (Stored['hostAudio'] is bool) {
            _HostAudioEnabled = Stored['hostAudio'] as bool;
          }
          if (Stored['showPerfHud'] is bool) {
            _ShowPerfHud = Stored['showPerfHud'] as bool;
          }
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

      final InitialConditions = await _ReadConditions();
      final InitialRate = InitialConditions?['refreshRate'];
      if (InitialRate is int && InitialRate >= 60) {
        _DisplayRefreshRate = InitialRate.clamp(60, 240);
      }

      if (_PreferNativeDirect) {
        // Android 局域网直连直接启动原生 MediaCodec + SurfaceProducer，不冷启 WebView
        _Loaded = true;
        unawaited(_Connect());
        return;
      }
      await _EnsureWebViewLoaded();
    } catch (Error, Stack) {
      debugPrint('MobileDesktop _Load error: $Error\n$Stack');
      _Report(ConnectionMessage(Error), Failed: true);
    }
  }

  void _Event(JavaScriptMessage Event) {
    if (!mounted) return;
    final Data = jsonDecode(Event.message) as Map<String, dynamic>;
    if (Data['type'] == 'ready') {
      if (!_WebReady.isCompleted) _WebReady.complete();
      if (!_Loaded) {
        _Loaded = true;
        unawaited(_Connect());
      }
      return;
    }
    _HandleStreamEvent(Data);
  }

  void _HandleStreamEvent(Map<String, dynamic> Data) {
    if (!mounted) return;
    if (Data['generation'] != _Epoch || _Active == null) return;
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
        final BufW =
            Value is Map ? (Value['bufWidth'] as num?)?.toInt() ?? VidW : VidW;
        final BufH =
            Value is Map ? (Value['bufHeight'] as num?)?.toInt() ?? VidH : VidH;
        final CropL =
            Value is Map ? (Value['cropLeft'] as num?)?.toInt() ?? 0 : 0;
        final CropT =
            Value is Map ? (Value['cropTop'] as num?)?.toInt() ?? 0 : 0;
        final HandlesCrop =
            Value is Map ? (Value['handlesCrop'] as bool? ?? true) : true;
        final SizeChanged = VidW > 0 &&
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
            _ToolbarExpanded = false;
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
        final Fps = (Value['fps'] as num?)?.round() ?? 0;
        final PresentFps = (Value['presentFps'] as num?)?.round() ?? Fps;
        final Low1Fps = (Value['low1Fps'] as num?)?.round() ?? 0;
        final MaxGapMs = (Value['maxGapMs'] as num?)?.round() ?? 0;
        final P95Ms = (Value['p95Ms'] as num?)?.round() ?? 0;
        final DecodeMs = (Value['decodeMs'] as num?)?.toDouble() ?? 0;
        final RttMs = (Value['rttMs'] as num?)?.toDouble() ?? 0;
        final Mbps = (Value['mbps'] as num?)?.toDouble() ?? 0;
        final CodecTag = (Value['codec'] as String? ?? '').toUpperCase();
        final JbMs = (Value['jbMs'] as num?)?.toDouble() ?? 0;
        final Dropped = (Value['dropped'] as num?)?.toInt() ?? 0;
        final Decoder = Value['decoder'] as String? ?? '';
        final Frames = (Value['frames'] as num?)?.toInt() ?? 0;
        debugPrint(
          'MobilePerf ${Value['width']}x${Value['height']} codec=$CodecTag decFps=$Fps presentFps=$PresentFps low1=$Low1Fps rtt=${RttMs}ms dec=${DecodeMs}ms mbps=$Mbps maxGap=${MaxGapMs}ms p95=${P95Ms}ms jb=${JbMs}ms drop=$Dropped lost=${Value['lost']} impl=$Decoder',
        );
        if (Frames > 0 && !_VideoLive) {
          _SetState(() {
            _VideoLive = true;
            _Failed = false;
            _ToolbarExpanded = false;
          });
          _TouchHud();
        }
        final DisplayFps = PresentFps > 0 ? PresentFps : Fps;
        final LatencyPart = RttMs > 0
            ? '延迟 ${RttMs < 10 ? RttMs.toStringAsFixed(1) : RttMs.round()}ms'
            : '缓冲 ${JbMs.round()}ms';
        final RatePart = Mbps > 0 ? ' · ${Mbps.toStringAsFixed(1)} Mbps' : '';
        final CodecPart = CodecTag.isNotEmpty ? '$CodecTag · ' : '';
        // 使用 ValueNotifier 更新遥测，绝不触发整页 setState 导致渲染重建卡顿
        _Telemetry.value = _DesktopTelemetry(
          Width: (Value['width'] as num?)?.toInt() ?? 0,
          Height: (Value['height'] as num?)?.toInt() ?? 0,
          Fps: DisplayFps,
          Low1Fps: Low1Fps,
          RttMs: RttMs,
          DecodeMs: DecodeMs,
          Mbps: Mbps,
          Codec: CodecTag,
          Stats:
              '$CodecPart${Value['width']}×${Value['height']} · ${DisplayFps}fps${Low1Fps > 0 ? ' (1%Low $Low1Fps)' : ''} · $LatencyPart$RatePart',
        );
        _PressureSamples = (Value['lossPercent'] as num? ?? 0) >= 5
            ? _PressureSamples + 1
            : 0;
        if (_PressureSamples >= 4 &&
            !_ThermalLimit &&
            _SelectedWidth > 1280) {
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
    if (!mounted || Epoch != _Epoch || _Background) return false;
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
    if (!mounted || Epoch != _Epoch || _Background) return false;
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
      if (_Ready) unawaited(_AutoSyncClipboard());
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
    if (!_Ready) return;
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
        if (!mounted || !_Ready || Profile == null) return;
        await Profile.Save(widget.Peer.Fingerprint);
        if (!mounted) return;
        _SetState(() {
          _Game = Profile;
          _EditGame = false;
        });
      } else {
        _SetState(() => _EditGame = !_EditGame);
      }
      if (_Game != null && !_UsingNative && _WebMounted) {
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

  /// 剪贴板强制默认后台静默双向同步（无开关、无审批弹窗）。
  Future<void> _AutoSyncClipboard({bool PreferLocal = false}) async {
    if (_ClipboardSyncing || _Background || !mounted) return;
    _ClipboardSyncing = true;
    try {
      final Local = (await Clipboard.getData(Clipboard.kTextPlain))?.text;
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
