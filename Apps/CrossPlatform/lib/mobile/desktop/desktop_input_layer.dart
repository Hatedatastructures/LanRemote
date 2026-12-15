part of 'desktop_page.dart';

extension _DesktopInputLayer on _MobileDesktopPageState {
  void _SendNativeInput(int Kind, [int A = 0, int B = 0]) {
    if (!_CanInput || !_UsingNative) return;
    final Packet = Uint8List(5);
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

  /// 发送手写笔原血压感与倾角事件（InputKind::PenPressure=14, InputKind::Pen=13 -> Windows POINTER_PEN_INFO）。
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

  void _SyncTouchKeepalive() {
    if (_NativeTouchSlots.isEmpty) {
      _NativeTouchKeepalive?.cancel();
      _NativeTouchKeepalive = null;
      return;
    }
    _NativeTouchKeepalive ??= Timer.periodic(
      const Duration(milliseconds: 200),
      (_) {
        if (!mounted ||
            !_CanInput ||
            !_UsingNative ||
            _NativeTouchSlots.isEmpty) {
          _NativeTouchKeepalive?.cancel();
          _NativeTouchKeepalive = null;
          return;
        }
        final NowMs = DateTime.now().millisecondsSinceEpoch;
        final Stale = <int>[];
        for (final Entry in _NativeTouchSlots.entries) {
          if (NowMs - Entry.value.LastMs > 15000) {
            Stale.add(Entry.key);
          } else {
            _SendNativeTouch(
              2,
              Entry.value.Slot,
              Entry.value.X12,
              Entry.value.Y12,
            );
          }
        }
        for (final Key in Stale) {
          final Removed = _NativeTouchSlots.remove(Key);
          _NativePointers.remove(Key);
          if (Removed != null) {
            _SendNativeTouch(4, Removed.Slot, Removed.X12, Removed.Y12);
          }
        }
        if (_NativeTouchSlots.isEmpty) {
          _NativeTouchKeepalive?.cancel();
          _NativeTouchKeepalive = null;
        }
      },
    );
  }

  void _CancelAllNativeTouches() {
    _NativeTouchKeepalive?.cancel();
    _NativeTouchKeepalive = null;
    if (_NativeTouchSlots.isEmpty) return;
    final Active = Map<int, ({int Slot, int X12, int Y12, int LastMs})>.from(
      _NativeTouchSlots,
    );
    _NativeTouchSlots.clear();
    for (final Entry in Active.values) {
      _SendNativeTouch(4, Entry.Slot, Entry.X12, Entry.Y12);
    }
  }

  void _ReleaseNativeInput() {
    _NativeHoldTimer?.cancel();
    _CancelAllNativeTouches();
    _NativePointers.clear();
    _NativeMany = false;
    _NativeDrag = false;
    _NativeLongPress = false;
    _NativePinching = false;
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
            ? (1.0 / Dpr)
            : FitCover
            ? (ViewW / VideoW > ViewH / VideoH
                  ? ViewW / VideoW
                  : ViewH / VideoH)
            : (ViewW / VideoW < ViewH / VideoH
                  ? ViewW / VideoW
                  : ViewH / VideoH);
        final DrawW = VideoW * BaseScale;
        final DrawH = VideoH * BaseScale;
        final OffsetX = (ViewW - DrawW) * 0.5;
        final OffsetY = (ViewH - DrawH) * 0.5;

        Offset ClampPan(Offset Candidate, double ZoomScale) {
          final ScaledW = DrawW * ZoomScale;
          final ScaledH = DrawH * ZoomScale;
          final double PanX;
          if (ScaledW <= ViewW) {
            PanX = (ViewW - ViewW * ZoomScale) * 0.5;
          } else {
            final MinX = ViewW - (OffsetX + DrawW) * ZoomScale;
            final MaxX = -OffsetX * ZoomScale;
            PanX = Candidate.dx.clamp(MinX, MaxX);
          }
          final double PanY;
          if (ScaledH <= ViewH) {
            PanY = (ViewH - ViewH * ZoomScale) * 0.5;
          } else {
            final MinY = ViewH - (OffsetY + DrawH) * ZoomScale;
            final MaxY = -OffsetY * ZoomScale;
            PanY = Candidate.dy.clamp(MinY, MaxY);
          }
          return Offset(PanX, PanY);
        }

        ({int X12, int Y12}) MapTouch12(Offset LocalPos) {
          final Tf = _NativeTransform.value;
          final CurScale = Tf.Scale;
          final BasePos = (LocalPos - Tf.Pan) / CurScale;
          final U = ((BasePos.dx - OffsetX) / DrawW).clamp(0.0, 1.0);
          final V = ((BasePos.dy - OffsetY) / DrawH).clamp(0.0, 1.0);
          return (
            X12: (U * 4095.0).round().clamp(0, 4095),
            Y12: (V * 4095.0).round().clamp(0, 4095),
          );
        }

        int? AllocTouchSlot(int PointerId, ({int X12, int Y12}) Pt, int NowMs) {
          final Existing = _NativeTouchSlots[PointerId];
          if (Existing != null) {
            _NativeTouchSlots[PointerId] = (
              Slot: Existing.Slot,
              X12: Pt.X12,
              Y12: Pt.Y12,
              LastMs: NowMs,
            );
            _SyncTouchKeepalive();
            return Existing.Slot;
          }
          final Used = {for (final V in _NativeTouchSlots.values) V.Slot};
          for (var Slot = 0; Slot < 10; ++Slot) {
            if (!Used.contains(Slot)) {
              _NativeTouchSlots[PointerId] = (
                Slot: Slot,
                X12: Pt.X12,
                Y12: Pt.Y12,
                LastMs: NowMs,
              );
              _SyncTouchKeepalive();
              return Slot;
            }
          }
          return null;
        }

        void UpdateCursor(Offset LocalPos, Offset? PrevPos) {
          final Tf = _NativeTransform.value;
          final CurScale = Tf.Scale;
          if (_Trackpad) {
            if (PrevPos != null) {
              final Step = (LocalPos - PrevPos).distance;
              // 动态速度曲线：微移精准定位 (1.15x)，快速滑动顺畅跨屏 (最高 2.35x)
              final Accel = (1.15 + (Step * 0.055)).clamp(1.15, 2.35);
              final Gain = Accel / CurScale;
              final Dx = (LocalPos.dx - PrevPos.dx) * Gain * 65535.0 / DrawW;
              final Dy = (LocalPos.dy - PrevPos.dy) * Gain * 65535.0 / DrawH;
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
            }
          } else {
            final BasePos = (LocalPos - Tf.Pan) / CurScale;
            final U = ((BasePos.dx - OffsetX) / DrawW).clamp(0.0, 1.0);
            final V = ((BasePos.dy - OffsetY) / DrawH).clamp(0.0, 1.0);
            _NativeCursorX = (U * 65535.0).round().clamp(0, 65535);
            _NativeCursorY = (V * 65535.0).round().clamp(0, 65535);
          }
          _SendNativeInput(1, _NativeCursorX, _NativeCursorY);
        }

        return Stack(
          fit: StackFit.expand,
          children: [
            Listener(
              behavior: HitTestBehavior.opaque,
              onPointerHover: (E) {
                if (E.kind == PointerDeviceKind.stylus ||
                    E.kind == PointerDeviceKind.invertedStylus) {
                  final Pt = MapTouch12(E.localPosition);
                  _SendNativePen(4, E, Pt.X12, Pt.Y12);
                }
              },
              onPointerDown: (E) {
                if (E.kind == PointerDeviceKind.stylus ||
                    E.kind == PointerDeviceKind.invertedStylus) {
                  final Pt = MapTouch12(E.localPosition);
                  _SendNativePen(1, E, Pt.X12, Pt.Y12);
                  return;
                }
                final NowMs = DateTime.now().millisecondsSinceEpoch;
                // 清理被系统边缘手势/误触吞掉抬起事件的僵尸指针，防止双指状态永久锁死
                final StalePointers = _NativePointers.entries
                    .where((Item) => NowMs - Item.value.LastMs > 8000)
                    .map((Item) => Item.key)
                    .toList();
                for (final StaleId in StalePointers) {
                  _NativePointers.remove(StaleId);
                  final StaleTouch = _NativeTouchSlots.remove(StaleId);
                  if (StaleTouch != null) {
                    _SendNativeTouch(
                      4,
                      StaleTouch.Slot,
                      StaleTouch.X12,
                      StaleTouch.Y12,
                    );
                  }
                }
                if (_NativePointers.isEmpty) {
                  _NativeMany = false;
                  _NativePinching = false;
                  _NativeLongPress = false;
                  _SyncTouchKeepalive();
                }

                final TouchMode = !_Trackpad;
                _NativePointers[E.pointer] = (
                  Pos: E.localPosition,
                  Start: E.localPosition,
                  Moved: false,
                  Scroll: 0.0,
                  LastMs: NowMs,
                );
                if (_NativePointers.length > 1) {
                  _NativeMany = true;
                  _NativePinching = false;
                  _NativeHoldTimer?.cancel();
                  final List = _NativePointers.values.toList(growable: false);
                  final A = List[0].Pos;
                  final B = List[1].Pos;
                  final Span = (A - B).distance;
                  _NativeFirstSpan = Span < 1.0 ? 1.0 : Span;
                  _NativeLastSpan = _NativeFirstSpan;
                  _NativeLastCenter = (A + B) * 0.5;
                  if (TouchMode) {
                    if (_NativeTransform.value.Scale > 1.03 || FitPixel) {
                      _CancelAllNativeTouches();
                    } else {
                      final Pt = MapTouch12(E.localPosition);
                      final Slot = AllocTouchSlot(E.pointer, Pt, NowMs);
                      if (Slot != null) {
                        _SendNativeTouch(1, Slot, Pt.X12, Pt.Y12);
                      }
                    }
                  } else if (_NativeDrag) {
                    _SendNativeInput(2, 1, 0);
                    _NativeDrag = false;
                  }
                } else {
                  if (TouchMode) {
                    // Windows 原生多点触控：直接下发 Touch Down，滚动/点击/长按右键由 Windows 原生手势引擎无缝处理
                    final Pt = MapTouch12(E.localPosition);
                    final Slot = AllocTouchSlot(E.pointer, Pt, NowMs);
                    if (Slot != null) {
                      _SendNativeTouch(1, Slot, Pt.X12, Pt.Y12);
                    }
                  } else {
                    // 触控板模式落手不强制把 PC 光标拉回中心，仅启动长按计时器
                    _NativeHoldTimer?.cancel();
                    _NativeHoldTimer = Timer(
                      const Duration(milliseconds: 420),
                      () {
                        _NativeLongPress = true;
                        if (_Ready) unawaited(HapticCue.Grab());
                      },
                    );
                  }
                }
              },
              onPointerMove: (E) {
                if (E.kind == PointerDeviceKind.stylus ||
                    E.kind == PointerDeviceKind.invertedStylus) {
                  final Pt = MapTouch12(E.localPosition);
                  _SendNativePen(2, E, Pt.X12, Pt.Y12);
                  return;
                }
                final Entry = _NativePointers[E.pointer];
                if (Entry == null) return;
                final NowMs = DateTime.now().millisecondsSinceEpoch;
                final TouchMode = !_Trackpad;
                final Dist = (E.localPosition - Entry.Start).distance;
                final Moved = Entry.Moved || Dist > 2.5;
                if (_NativeMany && Moved) _NativeMultiMoved = true;
                var Scroll = Entry.Scroll;
                final PrevPos = Entry.Pos;
                _NativePointers[E.pointer] = (
                  Pos: E.localPosition,
                  Start: Entry.Start,
                  Moved: Moved,
                  Scroll: Scroll,
                  LastMs: NowMs,
                );
                if (_NativeMany && _NativePointers.length >= 2) {
                  final List = _NativePointers.values.toList(growable: false);
                  final A = List[0].Pos;
                  final B = List[1].Pos;
                  final Span = (A - B).distance.clamp(1.0, 10000.0);
                  final Center = (A + B) * 0.5;
                  final PinchThreshold = _NativeTransform.value.Scale > 1.02
                      ? 0.06
                      : 0.13;
                  if (!_NativePinching &&
                      ((Span / _NativeFirstSpan) - 1.0).abs() >
                          PinchThreshold) {
                    _NativePinching = true;
                    if (TouchMode) _CancelAllNativeTouches();
                  }
                  final Tf = _NativeTransform.value;
                  if (_NativePinching) {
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
                    // 未进入画面捏合缩放时，直接透传双指原生 Windows 触控
                    final TouchInfo = _NativeTouchSlots[E.pointer];
                    if (TouchInfo != null) {
                      final Pt = MapTouch12(E.localPosition);
                      _NativeTouchSlots[E.pointer] = (
                        Slot: TouchInfo.Slot,
                        X12: Pt.X12,
                        Y12: Pt.Y12,
                        LastMs: NowMs,
                      );
                      _SendNativeTouch(2, TouchInfo.Slot, Pt.X12, Pt.Y12);
                    }
                  } else {
                    final Dy = E.localPosition.dy - PrevPos.dy;
                    final Dx = E.localPosition.dx - PrevPos.dx;
                    if (Dy.abs() >= Dx.abs() * 0.5) {
                      Scroll += Dy;
                      final Steps = (Scroll / 6.0).truncate();
                      if (Steps != 0) {
                        _SendNativeInput(3, (Steps * 60) & 0xFFFF, 0);
                        Scroll -= Steps * 6.0;
                      }
                      _NativePointers[E.pointer] = (
                        Pos: E.localPosition,
                        Start: Entry.Start,
                        Moved: Moved,
                        Scroll: Scroll,
                        LastMs: NowMs,
                      );
                    }
                  }
                  _NativeLastSpan = Span;
                  _NativeLastCenter = Center;
                } else if (TouchMode) {
                  final TouchInfo = _NativeTouchSlots[E.pointer];
                  if (TouchInfo != null) {
                    final Pt = MapTouch12(E.localPosition);
                    _NativeTouchSlots[E.pointer] = (
                      Slot: TouchInfo.Slot,
                      X12: Pt.X12,
                      Y12: Pt.Y12,
                      LastMs: NowMs,
                    );
                    _SendNativeTouch(2, TouchInfo.Slot, Pt.X12, Pt.Y12);
                  }
                } else if (!_NativeMany && Moved) {
                  _NativeHoldTimer?.cancel();
                  if (!_NativeDrag && _NativeLongPress) {
                    _SendNativeInput(2, 1, 1);
                    _NativeDrag = true;
                    if (_Ready) unawaited(HapticCue.Grab());
                  }
                  UpdateCursor(E.localPosition, PrevPos);
                }
              },
              onPointerUp: (E) {
                if (E.kind == PointerDeviceKind.stylus ||
                    E.kind == PointerDeviceKind.invertedStylus) {
                  final Pt = MapTouch12(E.localPosition);
                  _SendNativePen(3, E, Pt.X12, Pt.Y12);
                  return;
                }
                final Entry = _NativePointers.remove(E.pointer);
                final TouchInfo = _NativeTouchSlots.remove(E.pointer);
                if (Entry == null && TouchInfo == null) return;
                _NativeHoldTimer?.cancel();
                if (TouchInfo != null) {
                  final Pt = MapTouch12(E.localPosition);
                  _SendNativeTouch(3, TouchInfo.Slot, Pt.X12, Pt.Y12);
                  _SyncTouchKeepalive();
                } else if (Entry != null && _Trackpad) {
                  if (_NativeDrag) {
                    _SendNativeInput(2, 1, 0);
                    _NativeDrag = false;
                  } else if (!_NativeMany && !Entry.Moved) {
                    final Btn = _NativeLongPress ? 2 : 1;
                    _SendNativeInput(2, Btn, 1);
                    _SendNativeInput(2, Btn, 0);
                  } else if (_NativeMany &&
                      !_NativePinching &&
                      !_NativeMultiMoved &&
                      _NativePointers.isEmpty &&
                      !Entry.Moved) {
                    // 双指轻点触发右键（任一手指移动过则视为滚动/缩放，绝不误触右键）
                    _SendNativeInput(2, 2, 1);
                    _SendNativeInput(2, 2, 0);
                  }
                }
                if (_NativePointers.isEmpty) {
                  if (_NativePinching && _NativeTransform.value.Scale <= 1.04) {
                    _NativeTransform.value = (Scale: 1.0, Pan: Offset.zero);
                    HapticCue.Detent();
                  }
                  _CancelAllNativeTouches();
                  _NativeMany = false;
                  _NativeMultiMoved = false;
                  _NativeLongPress = false;
                  _NativePinching = false;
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
