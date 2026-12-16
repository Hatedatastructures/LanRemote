'use strict';
const Contacts = new Map();
const TouchSlots = new Map();
let Drag = false, Many = false, Trackpad = false, HoldTimer, LongPress = false;
let X = 32767, Y = 32767;
let FirstSpan = 0, LastSpan = 0, Pinching = false, LastCenter;
let CachedRect = null, MoveFrame = null, PendingMove = false;
function RefreshVideoRect() {
  CachedRect = Video.getBoundingClientRect();
  return CachedRect;
}
window.addEventListener('resize', () => { CachedRect = null; });
function SendInput(Kind,A=0,B=0,FinalPosition=false) {
  if (!InputAllowed || InputChannel?.readyState !== 'open') return;
  // 拥塞时只舍弃可被替换的中间位置，保留触点状态变化和按键前的最终位置。
  if (InputChannel.bufferedAmount > 32768 &&
      ((Kind === 1 && !FinalPosition) || (Kind === 12 && (A >>> 12) === 2))) return;
  InputChannel.send(new Uint8Array([Kind,A>>8,A,B>>8,B]));
}
function SendTouch(Phase, Slot, X12, Y12) {
  SendInput(12, ((Phase & 0xF) << 12) | (X12 & 0xFFF), ((Slot & 0xF) << 12) | (Y12 & 0xFFF));
}
function CancelAllTouches() {
  for (const Slot of TouchSlots.values()) SendTouch(4, Slot, 0, 0);
  TouchSlots.clear();
}
function AllocTouchSlot(PointerId) {
  if (TouchSlots.has(PointerId)) return TouchSlots.get(PointerId);
  const Used = new Set(TouchSlots.values());
  for (let S = 0; S < 10; S++) {
    if (!Used.has(S)) { TouchSlots.set(PointerId, S); return S; }
  }
  return null;
}
function VideoBounds() {
  if (!Video.videoWidth || !Video.videoHeight) return null;
  const Rect = CachedRect || RefreshVideoRect();
  const Cover = typeof DocumentMode !== 'undefined' && DocumentMode === 'cover';
  const Scale = Cover
    ? Math.max(Rect.width/Video.videoWidth, Rect.height/Video.videoHeight)
    : Math.min(Rect.width/Video.videoWidth, Rect.height/Video.videoHeight);
  const Width = Video.videoWidth*Scale, Height = Video.videoHeight*Scale;
  if (!(Width > 0 && Height > 0)) return null;
  return {Width, Height, Left:Rect.left+(Rect.width-Width)/2, Top:Rect.top+(Rect.height-Height)/2};
}
function MapTouch12(Event) {
  const Bounds = VideoBounds();
  if (!Bounds) return null;
  const U = Math.max(0, Math.min(1, (Event.clientX-Bounds.Left)/Bounds.Width));
  const V = Math.max(0, Math.min(1, (Event.clientY-Bounds.Top)/Bounds.Height));
  return { x12: Math.round(U * 4095), y12: Math.round(V * 4095) };
}
function CancelPendingMove() {
  if (MoveFrame !== null) cancelAnimationFrame(MoveFrame);
  MoveFrame = null;
  PendingMove = false;
}
function EmitPosition(Required) {
  SendInput(1, X, Y, Required);
  if (Trackpad) FollowPoint(X, Y);
}
function QueuePointerMove(Immediate) {
  if (Immediate) {
    CancelPendingMove();
    EmitPosition(true);
  } else if (MoveFrame !== null) {
    PendingMove = true;
  } else {
    EmitPosition(false);
    MoveFrame = requestAnimationFrame(() => {
      MoveFrame = null;
      if (PendingMove) EmitPosition(false);
      PendingMove = false;
    });
  }
}
function ReleaseInput() {
  clearTimeout(HoldTimer); CancelAllTouches(); Contacts.clear(); LongPress = Drag = Many = Pinching = false;
  CancelPendingMove();
  SendInput(6);
}
function Position(Event, Previous, Immediate = false) {
  const Bounds = VideoBounds();
  if (!Bounds) return false;
  const {Width,Height,Left,Top} = Bounds;
  const Bound = V => Math.max(0, Math.min(65535, Math.round(V)));
  if (Trackpad) {
    if (Previous) {
      const Gain = Event.pointerType === 'touch' ? 1.35 : 1.0;
      X = Bound(X+(Event.clientX-Previous.x)*Gain*65535/Width);
      Y = Bound(Y+(Event.clientY-Previous.y)*Gain*65535/Height);
    }
  } else {
    const U = (Event.clientX-Left)/Width;
    const V = (Event.clientY-Top)/Height;
    if (!Previous && (U<0 || V<0 || U>1 || V>1)) return false;
    X = Bound(U*65535); Y = Bound(V*65535);
  }
  QueuePointerMove(Immediate); return true;
}
function Click(Button) { SendInput(2,Button,1); SendInput(2,Button,0); }
Video.addEventListener('contextmenu',E=>E.preventDefault());
Video.addEventListener('pointerdown', E => {
  if (!Video.videoWidth) return;
  RefreshVideoRect();
  const TouchMode = !Trackpad && E.pointerType === 'touch';
  if (!TouchMode && !Contacts.size && !Position(E,null,true)) return;
  Video.setPointerCapture(E.pointerId);
  Contacts.set(E.pointerId,{x:E.clientX,y:E.clientY,startX:E.clientX,startY:E.clientY,moved:false,scroll:0});
  if (Contacts.size>1) {
    Many=true; clearTimeout(HoldTimer);
    const [A,B]=Contacts.values();
    FirstSpan=LastSpan=Math.max(1,Math.hypot(A.x-B.x,A.y-B.y));
    LastCenter={x:(A.x+B.x)/2,y:(A.y+B.y)/2};
    if (TouchMode) {
      if (Zoom>1 || (DocumentMode!=='fit' && DocumentMode!=='cover')) CancelAllTouches();
      else {
        const Pt = MapTouch12(E); const Slot = AllocTouchSlot(E.pointerId);
        if (Pt && Slot !== null) SendTouch(1, Slot, Pt.x12, Pt.y12);
      }
    } else if (Drag) { QueuePointerMove(true); SendInput(2,1,0); Drag=false; }
  } else if (TouchMode) {
    const Pt = MapTouch12(E); const Slot = AllocTouchSlot(E.pointerId);
    if (Pt && Slot !== null) SendTouch(1, Slot, Pt.x12, Pt.y12);
  } else {
    HoldTimer=setTimeout(()=>{LongPress=true; Report('grab',null);},420);
  }
});
Video.addEventListener('pointermove', E => {
  const P=Contacts.get(E.pointerId); if (!P) return;
  const TouchMode = !Trackpad && E.pointerType === 'touch';
  const Slop = E.pointerType === 'touch' ? 5 : 3;
  P.moved ||= Math.hypot(E.clientX-P.startX,E.clientY-P.startY)>Slop;
  if (Many && Contacts.size>1) {
    const DeltaY=E.clientY-P.y;
    const DeltaX=E.clientX-P.x;
    P.x=E.clientX; P.y=E.clientY;
    const [A,B]=Contacts.values();
    const Span=Math.max(1,Math.hypot(A.x-B.x,A.y-B.y)), C={x:(A.x+B.x)/2,y:(A.y+B.y)/2};
    if (!Pinching && Math.abs(Span/FirstSpan-1)>0.08) {
      Pinching = true;
      if (TouchMode) CancelAllTouches();
    }
    if (Pinching) { ZoomAt(Span/LastSpan,C.x,C.y); CachedRect = null; }
    else if (Zoom>1 || (DocumentMode!=='fit' && DocumentMode!=='cover')) Viewport.scrollBy(LastCenter.x-C.x,LastCenter.y-C.y);
    else if (TouchMode) {
      const Slot = TouchSlots.get(E.pointerId); const Pt = MapTouch12(E);
      if (Slot !== undefined && Pt) SendTouch(2, Slot, Pt.x12, Pt.y12);
    } else if (Math.abs(DeltaY) >= Math.abs(DeltaX) * 0.65) {
      P.scroll+=DeltaY;
      const Steps = Math.trunc(P.scroll / 14);
      if (Steps !== 0) { SendInput(3, Steps * 120, 0); P.scroll -= Steps * 14; }
    }
    LastCenter=C; LastSpan=Span;
  } else if (TouchMode) {
    const Slot = TouchSlots.get(E.pointerId); const Pt = MapTouch12(E);
    if (Slot !== undefined && Pt) SendTouch(2, Slot, Pt.x12, Pt.y12);
  } else if (!Many && P.moved) {
    clearTimeout(HoldTimer);
    if (!Drag && (!Trackpad || LongPress)) { SendInput(2,1,1); Drag=true; Report('grab',null); }
    Position(E,P,false);
  }
  P.x=E.clientX; P.y=E.clientY;
});
Video.addEventListener('pointerup', E => {
  const P=Contacts.get(E.pointerId);
  const Slot = TouchSlots.get(E.pointerId);
  if (!P && Slot === undefined) return;
  clearTimeout(HoldTimer);
  if (Slot !== undefined) {
    TouchSlots.delete(E.pointerId);
    const Pt = MapTouch12(E);
    SendTouch(3, Slot, Pt ? Pt.x12 : 0, Pt ? Pt.y12 : 0);
  } else if (P) {
    if (Drag) {
      if (!Position(E,P,true)) QueuePointerMove(true);
      SendInput(2,1,0);
      Drag=false;
    }
    else if (!Many && !P.moved) Click(LongPress || E.button===2 ? 2 : 1);
  }
  Contacts.delete(E.pointerId);
  if (!Contacts.size) { if (Pinching) Report('zoom',Zoom); CancelAllTouches(); Many=false; LongPress=false; Pinching=false; }
});
Video.addEventListener('pointercancel',ReleaseInput);
window.addEventListener('blur',ReleaseInput);
window.ReleaseInput=ReleaseInput;
window.PointerMode=Value=>{ ReleaseInput(); Trackpad=Value; };
window.CommitText=Value=>{ for(let I=0; I<Value.length; I++) {
  const Unit=Value.charCodeAt(I);
  if(Unit===10) { SendInput(4,28,1); SendInput(4,28,0); }
  else if(Unit>=32 && Unit!==127) SendInput(5,Unit,0);
}};
window.SendKeyCombo=Codes=>{
  if(!Array.isArray(Codes)||!Codes.length) return;
  const Extended = Code => Code===0x5B || Code===0x5C || Code===0x5D ||
    (Code>=0x47 && Code<=0x53) || Code===0x35 || Code===0x37 || Code===0x38;
  for(const Code of Codes) SendInput(4,Code,1 | (Extended(Code)?2:0));
  for(let I=Codes.length-1; I>=0; I--) {
    const Code=Codes[I];
    SendInput(4,Code,Extended(Code)?2:0);
  }
};
