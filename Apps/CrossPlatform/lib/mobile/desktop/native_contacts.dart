import 'dart:ui' show Offset;

typedef TouchPoint = ({int X12, int Y12});

/// 同一触点只保存一个对象。槽位仅在向远端转发直接触控时占用。
final class NativeContact {
  NativeContact(this.Start, this.LastMs) : Pos = Start;

  final Offset Start;
  Offset Pos;
  int LastMs;
  bool Moved = false;
  double Scroll = 0;
  int? Slot;
  TouchPoint _Point = (X12: 0, Y12: 0);
  int _SentMs = 0;
}

final class NativeContacts {
  NativeContacts(this._Send);
  final void Function(int, int, int, int) _Send;
  final _Active = <int, NativeContact>{};
  int _Used = 0;
  bool Many = false;
  bool MultiMoved = false;
  bool Pinching = false;

  bool get HasPair => _Active.length >= 2;
  bool get IsEmpty => _Active.isEmpty;
  bool get Touching => _Used != 0;

  ({double Span, Offset Center}) get Pair {
    final A = _Active.values.first.Pos;
    final B = _Active.values.elementAt(1).Pos;
    return (Span: (A - B).distance, Center: (A + B) * 0.5);
  }

  NativeContact Down(int Id, Offset Pos, int Now) {
    _Active.removeWhere((Key, Entry) {
      if (Key != Id && Now - Entry.LastMs <= 8000) return false;
      _Cancel(Entry);
      return true;
    });
    if (IsEmpty) _Reset();
    final Entry = _Active[Id] = NativeContact(Pos, Now);
    if (HasPair) {
      Many = true;
      Pinching = false;
    }
    return Entry;
  }

  NativeContact? operator [](int Id) => _Active[Id];

  Offset Move(NativeContact Entry, Offset Pos, int Now) {
    final Previous = Entry.Pos;
    Entry.Pos = Pos;
    Entry.LastMs = Now;
    Entry.Moved = Entry.Moved || (Pos - Entry.Start).distance > 2.5;
    if (Many && Entry.Moved) MultiMoved = true;
    return Previous;
  }

  void Touch(NativeContact Entry, TouchPoint Point, {bool Begin = false}) {
    final Current = Entry.Slot;
    var Slot = Current ?? 0;
    if (Current == null) {
      if (!Begin || _Used == 0x3ff) return;
      while (_Used & (1 << Slot) != 0) {
        ++Slot;
      }
      Entry.Slot = Slot;
      _Used |= 1 << Slot;
    }
    Entry._Point = Point;
    Entry._SentMs = Entry.LastMs;
    _Send(Current == null ? 1 : 2, Slot, Point.X12, Point.Y12);
  }

  NativeContact? Up(int Id) {
    final Entry = _Active.remove(Id);
    final Slot = Entry?.Slot;
    if (Slot != null) _Used &= ~(1 << Slot);
    return Entry;
  }

  void KeepAlive(int Now) {
    _Active.removeWhere((_, Entry) {
      final Slot = Entry.Slot;
      if (Slot == null) return false;
      if (Now - Entry._SentMs > 15000) {
        _Cancel(Entry);
        return true;
      }
      _Send(2, Slot, Entry._Point.X12, Entry._Point.Y12);
      return false;
    });
  }

  void _Cancel(NativeContact Entry) {
    final Slot = Entry.Slot;
    if (Slot == null) return;
    _Used &= ~(1 << Slot);
    Entry.Slot = null;
    _Send(4, Slot, Entry._Point.X12, Entry._Point.Y12);
  }

  void CancelTouches() {
    for (final Entry in _Active.values) {
      _Cancel(Entry);
    }
  }

  void _Reset() {
    Many = false;
    MultiMoved = false;
    Pinching = false;
  }

  void Clear() {
    CancelTouches();
    _Active.clear();
    _Reset();
  }
}
