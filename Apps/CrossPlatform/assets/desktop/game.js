'use strict';
const GameLayer = document.createElement('div');
GameLayer.style.cssText='position:fixed;inset:0;display:none;touch-action:none;user-select:none';
document.body.append(GameLayer);
const DefaultPositions = {stick:[0.18,0.72],look:[0.71,0.41],action:[0.81,0.76],fire:[0.90,0.60]};
const DirectionKeys = [17,32,31,30];
let GameSettings, Editing=false;
const Fingers=new Map(), DownKeys=new Set();
function GameKey(Code,Down) {
  if (Down === DownKeys.has(Code)) return;
  if (Down) DownKeys.add(Code); else DownKeys.delete(Code);
  SendInput(4,Code,Down?1:0);
}
function ReleaseGame() {
  for (const Code of DownKeys) SendInput(4,Code,0);
  if ([...Fingers.values()].some(F=>F.role==='fire')) SendInput(2,1,0);
  Fingers.clear(); DownKeys.clear();
  SendInput(6);
}
function ExitGame() {
  ReleaseGame(); SendInput(8,0,0);
  GameLayer.replaceChildren(); GameLayer.style.display='none'; GameSettings=null;
}
function StartGame(Settings,Edit) {
  ExitGame(); GameSettings=Settings; Editing=Edit;
  GameLayer.style.display='block';
  if(!Editing) SendInput(8,1,0);
  for (const [Role,Caption] of Object.entries({stick:'移动',look:'视角',action:Settings.keyName,fire:'点击'})) {
    const Button=document.createElement('button'), P=Settings.positions?.[Role] ?? DefaultPositions[Role];
    Button.type='button'; Button.textContent=Caption;
    Button.style.cssText='position:absolute;transform:translate(-50%,-50%);border:1px solid white;border-radius:50%;background:#1b2737;color:white;touch-action:none;overflow:hidden';
    Button.style.left=(P[0]*100)+'%'; Button.style.top=(P[1]*100)+'%';
    const Diameter=(Role==='stick'?104:Role==='look'?116:58)*Settings.scale;
    Button.style.width=Button.style.height=Diameter+'px';
    Button.style.opacity=Editing?'0.87':String(Settings.opacity);
    GameLayer.append(Button);
    Button.addEventListener('pointerdown',Event=>{
      if ([...Fingers.values()].some(F=>F.role===Role)) return;
      Button.setPointerCapture(Event.pointerId);
      Fingers.set(Event.pointerId,{role:Role,x:Event.clientX,y:Event.clientY});
      if(Editing) return;
      if(Role==='action') GameKey(Settings.scan,true);
      if(Role==='fire') SendInput(2,1,1);
      if(Role==='stick') Move(Event);
    });
    function Move(Event) {
      const Finger=Fingers.get(Event.pointerId);
      if (!Finger) return;
      if (Editing) {
        const Bound=V=>Math.max(0.08,Math.min(0.92,V));
        const Position=[Bound(Event.clientX/innerWidth),Bound(Event.clientY/innerHeight)];
        GameSettings.positions[Role]=Position;
        Button.style.left=(Position[0]*100)+'%'; Button.style.top=(Position[1]*100)+'%';
      } else if (Role==='look') {
        const Bound=V=>Math.max(-4096,Math.min(4096,Math.round(V*Settings.sensitivity)));
        const Dx=Bound(Event.clientX-Finger.x),Dy=Bound(Event.clientY-Finger.y);
        if(Dx||Dy) SendInput(10,Dx,Dy);
      } else if (Role==='stick') {
        const Box=Button.getBoundingClientRect(),X=(Event.clientX-Box.left)/Box.width-0.5,Y=(Event.clientY-Box.top)/Box.height-0.5;
        [Y<-.14,X>.14,Y>.14,X<-.14].forEach((Down,I)=>GameKey(DirectionKeys[I],Down));
      }
      Finger.x=Event.clientX; Finger.y=Event.clientY;
    }
    function Lift(Event) {
      if(!Fingers.delete(Event.pointerId)) return;
      if(Editing){ Report('layout',GameSettings.positions); return; }
      if(Role==='stick') DirectionKeys.forEach(K=>GameKey(K,false));
      if(Role==='action') GameKey(Settings.scan,false);
      if(Role==='fire') SendInput(2,1,0);
    }
    Button.addEventListener('pointermove',Move);
    for(const Type of ['pointerup','pointercancel','lostpointercapture'])Button.addEventListener(Type,Lift);
  }
}
window.addEventListener('blur',ReleaseGame);
window.StartGame=StartGame; window.ExitGame=ExitGame;

