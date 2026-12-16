part of 'desktop_page.dart';

extension _DesktopNativeSession on _MobileDesktopPageState {
  (int, int) _PhoneMatchedResolution() {
    final ViewData = View.of(context);
    final HardwareSize = ViewData.display.size;
    final WindowSize = ViewData.physicalSize;
    // 检测是否处于平板小窗/分屏模式（窗口比例与整屏硬件比例差异明显时按实际视口比例匹配，避免底部/上下大片黑边）；
    // 全屏模式下严格按物理屏幕像素输出（小米平板 2880×1800、一加手机 2772×1240），并随横竖屏切换自动翻转。
    Size Target = (HardwareSize.width > 0 && HardwareSize.height > 0)
        ? HardwareSize
        : WindowSize;
    if (HardwareSize.width > 0 &&
        HardwareSize.height > 0 &&
        WindowSize.width > 0 &&
        WindowSize.height > 0) {
      final HwLong = HardwareSize.width >= HardwareSize.height
          ? HardwareSize.width
          : HardwareSize.height;
      final HwShort = HardwareSize.width >= HardwareSize.height
          ? HardwareSize.height
          : HardwareSize.width;
      final WinLong = WindowSize.width >= WindowSize.height
          ? WindowSize.width
          : WindowSize.height;
      final WinShort = WindowSize.width >= WindowSize.height
          ? WindowSize.height
          : WindowSize.width;
      final IsFreeformOrSplit =
          WinLong < HwLong * 0.90 || WinShort < HwShort * 0.90;
      if (IsFreeformOrSplit) {
        final HwAspect = HwLong / HwShort;
        final WinAspect = WinLong / WinShort;
        if ((WinAspect - HwAspect).abs() > 0.12) {
          Target = WindowSize;
        }
      }
    }
    final LongSide = Target.width >= Target.height
        ? Target.width
        : Target.height;
    final ShortSide = Target.width >= Target.height
        ? Target.height
        : Target.width;
    if (LongSide <= 0 || ShortSide <= 0) return (2400, 1080);
    final RawW = _Landscape ? LongSide : ShortSide;
    final RawH = _Landscape ? ShortSide : LongSide;
    final Width = (RawW.round().clamp(640, 4096)) & ~1;
    final Height = (RawH.round().clamp(480, _Landscape ? 2160 : 3840)) & ~1;
    return (Width, Height);
  }

  List<_ResolutionPreset> _BuildResolutionList() {
    final Phone = _PhoneMatchedResolution();
    final Base = <_ResolutionPreset>[
      _ResolutionPreset(
        Width: Phone.$1,
        Height: Phone.$2,
        Note: '匹配当前屏幕 · 原生无黑边',
        Quality: _QualityForSize(Phone.$1, Phone.$2),
        IsPhoneMatch: true,
      ),
      const _ResolutionPreset(
        Width: 3840,
        Height: 2160,
        Note: '4K 超清 · 16:9',
        Quality: DesktopQuality.Uhd4K,
      ),
      const _ResolutionPreset(
        Width: 2560,
        Height: 1440,
        Note: '2K 清晰 · 16:9',
        Quality: DesktopQuality.Qhd2K,
      ),
      const _ResolutionPreset(
        Width: 2560,
        Height: 1080,
        Note: '超宽屏 · 21:9',
        Quality: DesktopQuality.Qhd2K,
      ),
      const _ResolutionPreset(
        Width: 1920,
        Height: 1080,
        Note: '全高清 · 16:9',
        Quality: DesktopQuality.High,
      ),
      const _ResolutionPreset(
        Width: 1600,
        Height: 900,
        Note: '高清+ · 16:9',
        Quality: DesktopQuality.High,
      ),
      const _ResolutionPreset(
        Width: 1280,
        Height: 720,
        Note: '标清流畅 · 16:9',
        Quality: DesktopQuality.Balanced,
      ),
      const _ResolutionPreset(
        Width: 854,
        Height: 480,
        Note: '极速省流 · 16:9',
        Quality: DesktopQuality.Economy,
      ),
    ];
    final Seen = <String>{};
    final Result = <_ResolutionPreset>[];
    for (final Item in Base) {
      if (Seen.add(Item.Label)) Result.add(Item);
    }
    return Result;
  }

  Future<void> _ProbeHostVirtualDisplay() async {
    try {
      final Wire = await widget.Peer.Open(widget.Identity);
      try {
        await Wire.Send(WireKind.HostInfoReq);
        final Reply = await Wire.Read(const Duration(seconds: 4));
        if (Reply.Kind == WireKind.HostInfoReply && Reply.Body.isNotEmpty) {
          final Data = jsonDecode(utf8.decode(Reply.Body));
          if (Data is Map<String, dynamic> && mounted) {
            final Ready = Data['virtualDisplayReady'] == true;
            if (Ready != _HostVirtualDisplayReady) {
              _SetState(() => _HostVirtualDisplayReady = Ready);
            }
          }
        }
      } finally {
        Wire.Close();
      }
    } catch (_) {}
  }

  Future<void> _Connect() async {
    if (!mounted || _Exiting || !_Loaded || _Background || _Active != null)
      return;
    final Epoch = ++_Epoch;
    _Recovery?.cancel();
    bool Retry = false;
    if (!await _AllowNetwork(Epoch)) {
      if (mounted && _Epoch == Epoch) _Report('桌面串流已暂停。', Failed: true);
      return;
    }
    final EffectiveFps = _ThermalLimit ? 30 : _ResolvedTargetFps();
    final PhoneSize = _MatchPhoneResolution ? _PhoneMatchedResolution() : null;
    final TargetWidth = _ThermalLimit ? 854 : (PhoneSize?.$1 ?? _SelectedWidth);
    final TargetHeight = _ThermalLimit
        ? 480
        : (PhoneSize?.$2 ?? _SelectedHeight);
    final Active = DesktopSession(
      widget.Peer,
      widget.Identity,
      _Quality,
      ViewOnly: widget.ViewOnly,
      UseTls: _UseTls,
      TargetFps: EffectiveFps,
      CustomWidth: TargetWidth,
      CustomHeight: TargetHeight,
      CustomKbps: _BitrateKbps > 0 ? _BitrateKbps : null,
      VirtualDisplay: _VirtualDisplayMode || _ExtendSecondScreen,
      AllowPhysicalFallback: true,
      NativeDirect: _PreferNativeDirect,
      PreferHevc: _PreferHevc,
      ExtendSecondScreen: _ExtendSecondScreen,
      PreferHdr10: _PreferHdr10,
    )..Resume = _Resume;
    Active.OnPrivacyReply = (Blank, Lock) {
      if (mounted && Epoch == _Epoch) {
        _SetState(() {
          _PrivacyBlank = Blank;
          _LockOnDisconnect = Lock;
        });
      }
    };
    Active.OnScreenScaleReply = (Current, Recommended, Values) {
      if (mounted && Epoch == _Epoch) {
        _HostScale.value = (
          Current: Current,
          Recommended: Recommended,
          Values: Values,
        );
      }
    };
    _PressureSamples = 0;
    _LossSequence = null;
    _Telemetry.value = const DesktopTelemetry();
    _HostScale.value = (Current: 0, Recommended: 0, Values: const []);
    _SetState(() {
      _Active = Active;
      _Failed = false;
      _Status = _VirtualDisplayMode
          ? '正在创建 $TargetWidth × $TargetHeight 虚拟屏…'
          : '正在连接 ${widget.Peer.Name}…';
    });
    try {
      await Active.Run(
        Status: (Message) {
          if (_Epoch == Epoch) _Report(Message);
        },
        Answer: (Offer, Peer, Local) async {
          if (!mounted || Epoch != _Epoch) throw const MobileIssue('会话已关闭。');
          if (Offer.startsWith('{')) {
            final Decoded = jsonDecode(Offer);
            if (Decoded is Map && Decoded['native'] == true) {
              final NativeHost = Decoded['host'] as String? ?? Peer;
              final NativePort = (Decoded['port'] as num?)?.toInt() ?? 0;
              final NativeUdpPort = (Decoded['udpPort'] as num?)?.toInt() ?? 0;
              final NativeKey = Decoded['key'] as String? ?? '';
              final NativeW =
                  (Decoded['width'] as num?)?.toInt() ?? TargetWidth;
              final NativeH =
                  (Decoded['height'] as num?)?.toInt() ?? TargetHeight;
              final NativeFps =
                  (Decoded['fps'] as num?)?.toInt() ?? EffectiveFps;
              final NativeCodec = Decoded['codec'] as String? ?? 'h264';
              final NativeHdr = Decoded['hdr'] == true;
              final HostHdrSupported = Decoded['hdrSupported'] == true;
              _NativeStartInFlight = true;
              final ({int TextureId, String Decoder}) Started;
              try {
                Started = await NativeDesktopBridge.Start(
                  Host: NativeHost,
                  Port: NativePort,
                  UdpPort: NativeUdpPort,
                  Key: NativeKey,
                  Width: NativeW,
                  Height: NativeH,
                  Fps: NativeFps,
                  Codec: NativeCodec,
                  AudioEnabled: _HostAudioEnabled,
                  Hdr: NativeHdr,
                  FullFps: _PerfFullFps,
                  FullBitrate: false,
                  Generation: Epoch,
                );
              } finally {
                _NativeStartInFlight = false;
              }
              if (!mounted || Epoch != _Epoch) {
                unawaited(NativeDesktopBridge.Stop(Generation: Epoch));
                throw const MobileIssue('会话已关闭。');
              }
              final RawDisplays = Decoded['displays'];
              final ParsedDisplays = <Map<String, dynamic>>[];
              if (RawDisplays is List) {
                for (final Entry in RawDisplays) {
                  if (Entry is Map) {
                    ParsedDisplays.add(Map<String, dynamic>.from(Entry));
                  }
                }
              }
              final ActiveDisp =
                  (Decoded['activeDisplay'] as num?)?.toInt() ?? 0;
              _SetState(() {
                _UsingNative = true;
                _NativeTextureId = Started.TextureId;
                _NativeWidth = NativeW;
                _NativeHeight = NativeH;
                _HostDisplays = ParsedDisplays;
                _ActiveDisplayId = ActiveDisp;
                _HostHdrSupported = HostHdrSupported;
                _ActiveHdr10 = HostHdrSupported && NativeHdr;
                if (!HostHdrSupported) {
                  _PreferHdr10 = false;
                }
              });
              return '{"native":true}';
            }
          }
          if (!_WebReady.isCompleted) {
            await _EnsureWebViewLoaded();
          }
          if (!mounted || _Exiting || Epoch != _Epoch) {
            throw const MobileIssue('会话已关闭。');
          }
          debugPrint('MobileDesktop Answer start peer=$Peer local=$Local');
          final Result = _Answer = Completer<String>();
          final Response = Result.future.timeout(const Duration(seconds: 10));
          try {
            await _Web.runJavaScript(
              'void StartDesktop(${jsonEncode(Offer)},${jsonEncode(Peer)},${jsonEncode(Local)},$Epoch,${jsonEncode(Active.IceServer)})',
            );
          } catch (Error) {
            if (!Result.isCompleted) Result.completeError(Error);
          }
          final AnswerSdp = await Response;
          return AnswerSdp;
        },
        Ready: () {
          if (mounted && Epoch == _Epoch) {
            if (!_UsingNative && _WebMounted) {
              unawaited(
                _Web.runJavaScript(
                  'PointerMode($_Trackpad); EnableInput(${!_Viewing && !_ToolOpen && !_Pip})',
                ),
              );
              unawaited(_ApplyViewport());
              if (_Game != null && !_Viewing && !_ToolOpen && !_Pip) {
                unawaited(
                  _Web.runJavaScript(
                    'StartGame(${jsonEncode(_Game!.ToJson())},$_EditGame)',
                  ),
                );
              }
            }
            _Retries = 0;
            _Sampling?.cancel();
            _Sampling = Timer.periodic(
              const Duration(seconds: 5),
              (_) => unawaited(_SampleConditions()),
            );
            final ActualW = _NativeWidth > 0 ? _NativeWidth : TargetWidth;
            final ActualH = _NativeHeight > 0 ? _NativeHeight : TargetHeight;
            _SetState(() {
              _Ready = !widget.ViewOnly;
              _Failed = false;
              _ExtendedDisplayActive =
                  _VirtualDisplayMode && _HostVirtualDisplayReady;
              _Status =
                  '${Active.RouteName} · $ActualW × $ActualH · ${EffectiveFps}Hz';
            });
            widget.OnConnected?.call();
            if (_SessionStartedAtMs == 0)
              _SessionStartedAtMs = DateTime.now().millisecondsSinceEpoch;
            _PublishLiveSession(
              Kind: LiveIslandKind.Session,
              Title: '正在远控 ${widget.Peer.Name}',
              Body: '${Active.RouteName} · $ActualW × $ActualH',
              ShortText: widget.Peer.Name,
              Chronometer: true,
            );
            unawaited(_ProbeHostVirtualDisplay());
            if (_CanSync) unawaited(_AutoSyncClipboard(PreferLocal: true));
            Active.RequestScreenScaleQuery();
          }
        },
      );
    } catch (Error, Stack) {
      debugPrint(
        'MobileDesktop _Connect error (${Error.runtimeType}): $Error\n$Stack',
      );
      if (_Epoch == Epoch) {
        final IsBusy = Error is PeerRejected && Error.Code == 4;
        final DirectFailedBeforeVideo =
            Active.NativeDirect &&
            !_VideoLive &&
            !_DirectFallbackToWeb &&
            !IsBusy &&
            (Error is PeerRejected && (Error.Code == 5 || Error.Code == 8) ||
                Error is PlatformException ||
                Error is TimeoutException ||
                Error is LinkLost ||
                Error is SocketException && Error is! HandshakeException);
        if (DirectFailedBeforeVideo) {
          // 局域网原生直连通道异常时，自动无感兜底切换到 WebRTC 链路，保证永不死等
          _DirectFallbackToWeb = true;
          Retry = true;
          _Report('直连通道受阻，正在自动切换兼容链路…', Failed: false);
        } else {
          final Transport =
              Error is TimeoutException ||
              Error is SocketException && Error is! HandshakeException ||
              Error is LinkLost ||
              (IsBusy && Active.Resume != null);
          Retry = Transport && _Retries < 3;
          if (Retry &&
              widget.Peer.Relay != null &&
              !_UseTls &&
              Error is! PeerRejected) {
            _UseTls = true;
          }
          _Report(ConnectionMessage(Error), Failed: true);
        }
      }
    } finally {
      if (mounted && _Epoch == Epoch) {
        _Resume = Active.Resume;
        _Pause(_Status, KeepFailed: true);
        if (Retry) {
          _PublishLiveSession(
            Kind: LiveIslandKind.Reconnecting,
            Title: '正在重连 ${widget.Peer.Name}',
            Body: '自动恢复链路中，请稍候…',
            ShortText: '重连中',
            Chronometer: false,
          );
          _ScheduleRecovery();
        } else {
          LiveIslandController.Instance.Remove(_LiveId);
        }
      }
    }
  }

  void _Pause(String Message, {bool KeepFailed = false}) {
    _Recovery?.cancel();
    _Sampling?.cancel();
    _HudIdleTimer?.cancel();
    ++_InputVersion;
    final PrevEpoch = _Epoch;
    ++_Epoch;
    final Active = _Active;
    if (Active != null) _Resume = Active.Resume;
    _Active = null;
    Active?.Close();
    if (_Answer?.isCompleted == false) {
      _Answer!.completeError(const MobileIssue('会话已关闭。'));
    }
    _Answer = null;
    if (_UsingNative || _NativeStartInFlight) {
      _ReleaseNativeInput();
      _NativeTransform.value = (Scale: 1.0, Pan: Offset.zero);
      NativeDesktopBridge.SetMicEnabled(false);
      unawaited(NativeDesktopBridge.Stop(Generation: PrevEpoch));
    }
    if (!_MicMuted) {
      unawaited(AudioNativeBridge.SetMicMuted(true));
    }
    if (_WebMounted && _Loaded) {
      unawaited(
        _Web.runJavaScript(
          'ExitGame(); ReleaseInput(); EndDesktop()',
        ).catchError((Object _) {}),
      );
    }
    _PressureSamples = 0;
    _LossSequence = null;
    _Telemetry.value = const DesktopTelemetry();
    _HostScale.value = (Current: 0, Recommended: 0, Values: const []);
    _SetState(() {
      _Ready = false;
      _Annotating = false;
      _InlineIme = false;
      _GyroAim = false;
      _VideoLive = false;
      _UsingNative = false;
      _MicMuted = true;
      _NativeTextureId = null;
      _NativeBufW = _NativeWidth;
      _NativeBufH = _NativeHeight;
      _NativeCropLeft = 0;
      _NativeCropTop = 0;
      _NativeHandlesCrop = true;
      _Status = Message;
      if (!KeepFailed) _Failed = false;
    });
  }

  void _SelectResolution(_ResolutionPreset Preset) {
    HapticCue.Detent();
    _MatchPhoneResolution = Preset.IsPhoneMatch;
    _SelectedWidth = Preset.Width;
    _SelectedHeight = Preset.Height;
    _Preferred = Preset.Quality;
    _Quality = _ThermalLimit ? DesktopQuality.Economy : Preset.Quality;
    if (Preset.IsPhoneMatch) {
      // 选择「匹配当前屏幕」时始终请求主机虚拟屏匹配真实物理像素，主机无驱动时由 AllowPhysicalFallback 无缝回退实体屏
      _VirtualDisplayMode = true;
    }
    unawaited(_SaveDesktopPrefs());
    _ReconnectAfterPause(
      _VirtualDisplayMode
          ? '正在创建 ${Preset.Label} 虚拟屏…'
          : '正在切换至 ${Preset.Label}…',
    );
  }
}
