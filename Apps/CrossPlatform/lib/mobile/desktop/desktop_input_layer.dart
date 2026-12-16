part of 'desktop_page.dart';

extension _DesktopInputLayer on _MobileDesktopPageState {
  void _SendNativeInput(int Kind, [int A = 0, int B = 0]) {
    if (!_CanInput || !_UsingNative) return;
    final Packet = _NativeInputPacket;
    Packet[0] = Kind & 0xFF;
    Packet[1] = (A >> 8) & 0xFF;
    Packet[2] = A & 0xFF;
    Packet[3] = (B >> 8) & 0xFF;
    Packet[4] = B & 0xFF;
    NativeDesktopBridge.SendInput(Packet);
  }

  void _SendNativeTouch(int Phase, int Slot, int X12, int Y12) {
    final A = ((Phase & 0xF) << 12) | (X12 & 0xFFF);
    final B = ((Slot & 0xF) << 12) | (Y12 & 0xFFF);
    _SendNativeInput(12, A, B);
  }

  /// 发送手写笔压感与倾角事件（InputKind::PenPressure=14, InputKind::Pen=13 -> Windows POINTER_PEN_INFO）。
  void _SendNativePen(int Phase, PointerEvent E, int X12, int Y12) {
    if (Phase == 1 || Phase == 2) {
      final PMax = E.pressureMax > E.pressureMin
          ? (E.pressureMax - E.pressureMin)
          : 1.0;
      final NormP = ((E.pressure - E.pressureMin) / PMax).clamp(0.0, 1.0);
      final Pressure = (NormP * 1024.0).round().clamp(1, 1024);
      final TiltRad = E.tilt.clamp(0.0, 1.57);
      final TiltDeg = TiltRad * 180.0 / 3.14159265;
      final TiltX = (TiltDeg * math.cos(E.orientation)).round().clamp(-90, 90);
      final TiltY = (TiltDeg * math.sin(E.orientation)).round().clamp(-90, 90);
      final PackedTilt = ((TiltX + 90) << 8) | ((TiltY + 90) & 0xFF);
      _SendNativeInput(14, Pressure, PackedTilt);
    }
    int Flags = 0;
    if ((E.buttons & kSecondaryStylusButton) != 0) Flags |= 1;
    if (E.kind == PointerDeviceKind.invertedStylus) Flags |= 2;
    final A = ((Phase & 0xF) << 12) | (X12 & 0xFFF);
    final B = ((Flags & 0xF) << 12) | (Y12 & 0xFFF);
    _SendNativeInput(13, A, B);
  }

  void _StopTouchKeepalive() {
    _NativeTouchKeepalive?.cancel();
    _NativeTouchKeepalive = null;
  }

  void _SyncTouchKeepalive() {
    if (!_Contacts.Touching) return _StopTouchKeepalive();
    _NativeTouchKeepalive ??= Timer.periodic(
      const Duration(milliseconds: 200),
      (_) {
        if (!mounted || !_CanInput || !_UsingNative)
          return _StopTouchKeepalive();
        _Contacts.KeepAlive(_ContactClock.elapsedMilliseconds);
        if (!_Contacts.Touching) _StopTouchKeepalive();
      },
    );
  }

  void _CancelAllNativeTouches() {
    _StopTouchKeepalive();
    _Contacts.CancelTouches();
  }

  void _ReleaseNativeInput() {
    _NativeHoldTimer?.cancel();
    _StopTouchKeepalive();
    _Contacts.Clear();
    _NativeDrag = false;
    _NativeLongPress = false;
    if (_UsingNative && _CanInput) {
      _SendNativeInput(6);
      for (final Slot in _ActivePads) {
        for (var Channel = 0; Channel <= 6; Channel++) {
          _SendNativeInput(11, (Slot << 8) | Channel, 0);
        }
      }
      _ActivePads.clear();
    }
  }

  Future<void> _CommitText(String Value) async {
    if (Value.isEmpty || !_CanInput) return;
    if (_UsingNative) {
      for (final Unit in Value.codeUnits) {
        if (Unit == 10) {
          _SendNativeInput(4, 28, 1);
          _SendNativeInput(4, 28, 0);
        } else if (Unit >= 32 && Unit != 127) {
          _SendNativeInput(5, Unit, 0);
        }
      }
      return;
    }
    if (_WebMounted) {
      await _Web.runJavaScript('CommitText(${jsonEncode(Value)})');
    }
  }

  Future<void> _SendCombo(List<int> Scancodes) async {
    if (!_CanInput) return;
    HapticCue.ModifierLock();
    if (_UsingNative) {
      for (final Code in Scancodes) {
        final ExtBit = _ExtendedScancodes.contains(Code) ? 2 : 0;
        _SendNativeInput(4, Code, 1 | ExtBit);
      }
      for (final Code in Scancodes.reversed) {
        final ExtBit = _ExtendedScancodes.contains(Code) ? 2 : 0;
        _SendNativeInput(4, Code, ExtBit);
      }
      return;
    }
    if (_WebMounted) {
      await _Web.runJavaScript('SendKeyCombo(${jsonEncode(Scancodes)})');
    }
  }

  Widget _BuildNativeVideoSurface(BuildContext Context) {
    final TextureId = _NativeTextureId;
    if (TextureId == null) return const SizedBox.shrink();
    final VideoW = _NativeWidth.toDouble().clamp(64.0, 4096.0);
    final VideoH = _NativeHeight.toDouble().clamp(64.0, 4096.0);
    final Dpr = MediaQuery.devicePixelRatioOf(Context).clamp(1.0, 4.0);
    return LayoutBuilder(
      builder: (_, Constraints) {
        final ViewW = Constraints.maxWidth.clamp(1.0, 10000.0);
        final ViewH = Constraints.maxHeight.clamp(1.0, 10000.0);
        final FitCover = _DocumentMode == 'cover';
        final FitPixel = _DocumentMode == 'pixel';
        final BaseScale = FitPixel
            ? 1.0 / Dpr
            : FitCover
            ? math.max(ViewW / VideoW, ViewH / VideoH)
            : math.min(ViewW / VideoW, ViewH / VideoH);
        final DrawW = VideoW * BaseScale;
        final DrawH = VideoH * BaseScale;
        final OffsetX = (ViewW - DrawW) * 0.5;
        final OffsetY = (ViewH - DrawH) * 0.5;

        Offset ClampPan(Offset Candidate, double Scale) {
          double Clamp(double Pos, double View, double Draw, double Origin) =>
              Draw * Scale <= View
              ? (View - View * Scale) * 0.5
              : Pos.clamp(View - (Origin + Draw) * Scale, -Origin * Scale);
          return Offset(
            Clamp(Candidate.dx, ViewW, DrawW, OffsetX),
            Clamp(Candidate.dy, ViewH, DrawH, OffsetY),
          );
        }

        TouchPoint MapTouch12(Offset Position) {
          final Tf = _NativeTransform.value;
          final Base = (Position - Tf.Pan) / Tf.Scale;
          int Encode(double Value) => (Value.clamp(0.0, 1.0) * 4095).round();
          return (
            X12: Encode((Base.dx - OffsetX) / DrawW),
            Y12: Encode((Base.dy - OffsetY) / DrawH),
          );
        }

        bool HandlePen(PointerEvent E, int Phase) {
          if (E.kind != PointerDeviceKind.stylus &&
              E.kind != PointerDeviceKind.invertedStylus)
            return false;
          final Point = MapTouch12(E.localPosition);
          _SendNativePen(Phase, E, Point.X12, Point.Y12);
          return true;
        }

        void UpdateTrackpadCursor(Offset Delta) {
          final Tf = _NativeTransform.value;
          final CurScale = Tf.Scale;
          final Gain =
              (1.15 + Delta.distance * 0.055).clamp(1.15, 2.35) / CurScale;
          final Dx = Delta.dx * Gain * 65535.0 / DrawW;
          final Dy = Delta.dy * Gain * 65535.0 / DrawH;
          _NativeCursorX = (_NativeCursorX + Dx).round().clamp(0, 65535);
          _NativeCursorY = (_NativeCursorY + Dy).round().clamp(0, 65535);
          if (_Follow &&
              (DrawW * CurScale > ViewW || DrawH * CurScale > ViewH)) {
            // Move the zoomed viewport only as the pointer reaches an edge.
            final Cursor =
                Offset(
                      OffsetX + DrawW * _NativeCursorX / 65535.0,
                      OffsetY + DrawH * _NativeCursorY / 65535.0,
                    ) *
                    CurScale +
                Tf.Pan;
            final Margin = math.min(24.0, math.min(ViewW, ViewH) * .1);
            final Visible = Offset(
              Cursor.dx.clamp(Margin, ViewW - Margin),
              Cursor.dy.clamp(Margin, ViewH - Margin),
            );
            if (Visible != Cursor) {
              final Pan = ClampPan(Tf.Pan + (Visible - Cursor), CurScale);
              if (Pan != Tf.Pan)
                _NativeTransform.value = (Scale: CurScale, Pan: Pan);
            }
          }
          _SendNativeInput(1, _NativeCursorX, _NativeCursorY);
        }

        return Stack(
          fit: StackFit.expand,
          children: [
            Listener(
              behavior: HitTestBehavior.opaque,
              onPointerHover: (E) => HandlePen(E, 4),
              onPointerDown: (E) {
                if (HandlePen(E, 1)) return;
                final Entry = _Contacts.Down(
                  E.pointer,
                  E.localPosition,
                  _ContactClock.elapsedMilliseconds,
                );
                _NativeHoldTimer?.cancel();
                if (_NativeDrag) {
                  _SendNativeInput(2, 1, 0);
                  _NativeDrag = false;
                }
                if (_Contacts.HasPair) {
                  final Pair = _Contacts.Pair;
                  _NativeLastSpan = _NativeFirstSpan = math.max(1.0, Pair.Span);
                  _NativeLastCenter = Pair.Center;
                  if (!_Trackpad &&
                      (_NativeTransform.value.Scale > 1.03 || FitPixel)) {
                    _CancelAllNativeTouches();
                    return;
                  }
                } else {
                  _NativeLongPress = false;
                }
                if (!_Trackpad) {
                  _Contacts.Touch(
                    Entry,
                    MapTouch12(E.localPosition),
                    Begin: true,
                  );
                  _SyncTouchKeepalive();
                } else if (!_Contacts.HasPair) {
                  _NativeHoldTimer = Timer(
                    const Duration(milliseconds: 420),
                    () {
                      _NativeLongPress = true;
                      if (_Ready) unawaited(HapticCue.Grab());
                    },
                  );
                }
              },
              onPointerMove: (E) {
                if (HandlePen(E, 2)) return;
                final Entry = _Contacts[E.pointer];
                if (Entry == null) return;
                final PrevPos = _Contacts.Move(
                  Entry,
                  E.localPosition,
                  _ContactClock.elapsedMilliseconds,
                );
                final TouchMode = !_Trackpad;
                if (_Contacts.HasPair) {
                  final Pair = _Contacts.Pair;
                  final Span = Pair.Span.clamp(1.0, 10000.0);
                  final Center = Pair.Center;
                  final PinchThreshold = _NativeTransform.value.Scale > 1.02
                      ? 0.06
                      : 0.13;
                  if (!_Contacts.Pinching &&
                      ((Span / _NativeFirstSpan) - 1.0).abs() >
                          PinchThreshold) {
                    _Contacts.Pinching = true;
                    if (TouchMode) _CancelAllNativeTouches();
                  }
                  final Tf = _NativeTransform.value;
                  if (_Contacts.Pinching) {
                    final Factor = Span / _NativeLastSpan;
                    final NextScale = (Tf.Scale * Factor).clamp(1.0, 4.0);
                    final BaseFocal = (_NativeLastCenter - Tf.Pan) / Tf.Scale;
                    final RawPan = Center - BaseFocal * NextScale;
                    _NativeTransform.value = NextScale <= 1.01
                        ? (Scale: 1.0, Pan: Offset.zero)
                        : (Scale: NextScale, Pan: ClampPan(RawPan, NextScale));
                  } else if (Tf.Scale > 1.02 || FitPixel) {
                    final Delta = Center - _NativeLastCenter;
                    _NativeTransform.value = (
                      Scale: Tf.Scale,
                      Pan: ClampPan(Tf.Pan + Delta, Tf.Scale),
                    );
                  } else if (TouchMode) {
                    _Contacts.Touch(Entry, MapTouch12(E.localPosition));
                  } else {
                    final Dy = E.localPosition.dy - PrevPos.dy;
                    final Dx = E.localPosition.dx - PrevPos.dx;
                    if (Dy.abs() >= Dx.abs() * 0.5) {
                      Entry.Scroll += Dy;
                      final Steps = (Entry.Scroll / 6.0).truncate();
                      if (Steps != 0) {
                        _SendNativeInput(3, (Steps * 60) & 0xFFFF, 0);
                        Entry.Scroll -= Steps * 6.0;
                      }
                    }
                  }
                  _NativeLastSpan = Span;
                  _NativeLastCenter = Center;
                } else if (TouchMode) {
                  _Contacts.Touch(Entry, MapTouch12(E.localPosition));
                } else if (!_Contacts.Many && Entry.Moved) {
                  _NativeHoldTimer?.cancel();
                  if (!_NativeDrag && _NativeLongPress) {
                    _SendNativeInput(2, 1, 1);
                    _NativeDrag = true;
                    if (_Ready) unawaited(HapticCue.Grab());
                  }
                  UpdateTrackpadCursor(E.localPosition - PrevPos);
                }
              },
              onPointerUp: (E) {
                if (HandlePen(E, 3)) return;
                final Entry = _Contacts.Up(E.pointer);
                if (Entry == null) return;
                _NativeHoldTimer?.cancel();
                final Slot = Entry.Slot;
                if (Slot != null) {
                  final Pt = MapTouch12(E.localPosition);
                  _SendNativeTouch(3, Slot, Pt.X12, Pt.Y12);
                  _SyncTouchKeepalive();
                } else if (_Trackpad) {
                  if (_NativeDrag) {
                    _SendNativeInput(2, 1, 0);
                    _NativeDrag = false;
                  } else if (!_Contacts.Many && !Entry.Moved) {
                    final Btn = _NativeLongPress ? 2 : 1;
                    _SendNativeInput(2, Btn, 1);
                    _SendNativeInput(2, Btn, 0);
                  } else if (_Contacts.Many &&
                      !_Contacts.Pinching &&
                      !_Contacts.MultiMoved &&
                      _Contacts.IsEmpty &&
                      !Entry.Moved) {
                    // 双指轻点触发右键（任一手指移动过则视为滚动/缩放，绝不误触右键）
                    _SendNativeInput(2, 2, 1);
                    _SendNativeInput(2, 2, 0);
                  }
                }
                if (_Contacts.IsEmpty) {
                  if (_Contacts.Pinching &&
                      _NativeTransform.value.Scale <= 1.04) {
                    _NativeTransform.value = (Scale: 1.0, Pan: Offset.zero);
                    HapticCue.Detent();
                  }
                  _StopTouchKeepalive();
                  _Contacts.Clear();
                  _NativeLongPress = false;
                }
              },
              onPointerCancel: (_) => _ReleaseNativeInput(),
              child: ColoredBox(
                color: _CanvasBg,
                child: ClipRect(
                  child: ValueListenableBuilder<({double Scale, Offset Pan})>(
                    valueListenable: _NativeTransform,
                    builder: (_, Tf, Child) {
                      final Matrix = Matrix4.identity()
                        ..translateByDouble(Tf.Pan.dx, Tf.Pan.dy, 0.0, 1.0)
                        ..scaleByDouble(Tf.Scale, Tf.Scale, 1.0, 1.0);
                      return Transform(
                        alignment: Alignment.topLeft,
                        transform: Matrix,
                        child: Child,
                      );
                    },
                    child: OverflowBox(
                      minWidth: 0,
                      maxWidth: double.infinity,
                      minHeight: 0,
                      maxHeight: double.infinity,
                      child: SizedBox(
                        width: DrawW,
                        height: DrawH,
                        child:
                            (!_NativeHandlesCrop &&
                                (_NativeBufW > _NativeWidth ||
                                    _NativeBufH > _NativeHeight ||
                                    _NativeCropLeft > 0 ||
                                    _NativeCropTop > 0))
                            ? ClipRect(
                                child: OverflowBox(
                                  alignment: Alignment.topLeft,
                                  minWidth: DrawW * (_NativeBufW / VideoW),
                                  maxWidth: DrawW * (_NativeBufW / VideoW),
                                  minHeight: DrawH * (_NativeBufH / VideoH),
                                  maxHeight: DrawH * (_NativeBufH / VideoH),
                                  child: Transform.translate(
                                    offset: Offset(
                                      -(_NativeCropLeft / VideoW) * DrawW,
                                      -(_NativeCropTop / VideoH) * DrawH,
                                    ),
                                    child: Texture(
                                      textureId: TextureId,
                                      filterQuality: FilterQuality.low,
                                    ),
                                  ),
                                ),
                              )
                            : Texture(
                                textureId: TextureId,
                                filterQuality: FilterQuality.low,
                              ),
                      ),
                    ),
                  ),
                ),
              ),
            ),
            // 放大时在顶部居中显示轻量化倍率还原胶囊，点击一键回 1.0×
            ValueListenableBuilder<({double Scale, Offset Pan})>(
              valueListenable: _NativeTransform,
              builder: (_, Tf, _) {
                if (Tf.Scale <= 1.03) return const SizedBox.shrink();
                return Positioned(
                  top:
                      MediaQuery.paddingOf(Context).top +
                      (_ShowPerfHud && !_DetailedHud ? 50 : 10),
                  left: 0,
                  right: 0,
                  child: Center(
                    child: Material(
                      color: _Colors.Floating,
                      shape: RoundedRectangleBorder(
                        borderRadius: BorderRadius.circular(999),
                        side: BorderSide(color: _Colors.Line),
                      ),
                      child: InkWell(
                        borderRadius: BorderRadius.circular(999),
                        onTap: () {
                          HapticCue.Detent();
                          _NativeTransform.value = (
                            Scale: 1.0,
                            Pan: Offset.zero,
                          );
                        },
                        child: Padding(
                          padding: const EdgeInsets.symmetric(
                            horizontal: 12,
                            vertical: 5,
                          ),
                          child: Row(
                            mainAxisSize: MainAxisSize.min,
                            children: [
                              Text(
                                '${Tf.Scale.toStringAsFixed(1)}×',
                                style: TextStyle(
                                  color: _Colors.Ink,
                                  fontSize: 12,
                                  fontWeight: FontWeight.w600,
                                  fontFeatures: [FontFeature.tabularFigures()],
                                ),
                              ),
                              const SizedBox(width: 6),
                              Text(
                                '还原',
                                style: TextStyle(
                                  color: _Colors.Accent,
                                  fontSize: 11.5,
                                  fontWeight: FontWeight.w600,
                                ),
                              ),
                            ],
                          ),
                        ),
                      ),
                    ),
                  ),
                );
              },
            ),
          ],
        );
      },
    );
  }
}
