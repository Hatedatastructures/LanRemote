'use strict';
// Drive the shipped WebView handlers with a deterministic frame clock and a memory-only channel.
const assert = require('node:assert/strict');
const test = require('node:test');
const {readFileSync} = require('node:fs');
const {join} = require('node:path');
const vm = require('node:vm');
const scripts = ['desktop.js','input.js'].map(name => new vm.Script(
  readFileSync(join(__dirname, '../../../Apps/CrossPlatform/assets/desktop', name), 'utf8'), {filename:name}));

function fixture() {
  const handlers = {}, frames = new Map(), packets = [];
  const on = (key, fn) => { handlers[key] = fn; };
  const video = {
    videoWidth: 800, videoHeight: 600, addEventListener:on, setPointerCapture(){},
    classList:{remove(){}}, getBoundingClientRect:()=>({left:0,top:0,width:800,height:600}),
  };
  let next = 0;
  const channel = {readyState:'open', bufferedAmount:0, close(){}, send(bytes) {
    assert.equal(bytes.length,5);
    packets.push([bytes[0], bytes[1]*256 + bytes[2], bytes[3]*256 + bytes[4]]);
  }};
  const context = vm.createContext({
    window:{addEventListener:on}, document:{getElementById:()=>video}, DesktopUi:{postMessage(){}},
    setTimeout(){}, clearTimeout(){}, clearInterval(){}, FollowPoint(){}, Zoom:1, DocumentMode:'fit',
    requestAnimationFrame(fn) { const id=next++; frames.set(id, fn); return id; },
    cancelAnimationFrame(id) { frames.delete(id); }, channel,
  });
  for (const script of scripts) script.runInContext(context);
  const connect = () => vm.runInContext('InputChannel=channel; window.EnableInput(true)',context);
  connect();
  return {channel, packets, connect, window:context.window,
    event(type,x=0,y=0,id=1,kind='mouse') {
      handlers[type]({pointerType:kind,pointerId:id,clientX:x,clientY:y,button:0});
    },
    paint(){ for (const [id,fn] of [...frames]) {frames.delete(id); fn();} },
  };
}

test('congestion preserves every touch down, up and cancel', () => {
  for (const end of ['pointerup','pointercancel']) for (const high of [1,2,3,0]) {
    const f=fixture();
    f.channel.bufferedAmount=high & 1 ? 32769 : 0;
    f.event('pointerdown',10,12,7,'touch');
    f.channel.bufferedAmount=high & 2 ? 65536 : 32768;
    f.event('pointermove',500,400,7,'touch');
    f.event(end,501,401,7,'touch');
    const phases=f.packets.filter(([k])=>k===12).map(([,a,b])=>[a>>>12,b>>>12]);
    assert.deepEqual(phases,[[1,0],...(high&2?[]:[[2,0]]),[end==='pointerup'?3:4,0]]);
  }
});

test('last drag position precedes button up even between two repaints', () => {
  for(let length=1; length<=128; length++) {
    const f=fixture();
    f.event('pointerdown',10,20);
    for(let i=0;i<length;i++) f.event('pointermove',100+i,100);
    f.event('pointerup',100+length,100);
    f.paint();
    assert.deepEqual(f.packets.at(-1),[2,1,0]);
    assert.deepEqual(f.packets.at(-2),[1,Math.round((100+length)*65535/800),Math.round(100*65535/600)]);
    assert.equal(f.packets.filter(([k])=>k===2).length,2);
  }
});

test('no old pointer work survives blur, input suspension or a new connection', () => {
  for(const stop of ['blur','disable','end']) {
    const f=fixture();
    f.event('pointerdown',10,20);
    f.event('pointermove',200,201);
    f.event('pointermove',202,203);
    if (stop==='blur') f.event('blur');
    if (stop==='disable') f.window.EnableInput(false);
    if (stop==='end') f.window.EndDesktop();
    f.connect();
    const old=f.packets.length;
    f.paint();
    f.event('pointermove',400,200);
    f.paint();
    assert.equal(f.packets.length,old,stop);
  }
});

test('the first drag sample is immediate and subsequent samples are coalesced', () => {
  const f=fixture();
  f.event('pointerdown',10,20);
  f.packets.length=0;
  f.event('pointermove',300,300);
  assert.deepEqual(f.packets.at(-1),[1,Math.round(300*65535/800),32768]);
  for(let x=301;x<=600;x++) f.event('pointermove',x,300);
  f.paint();
  assert.deepEqual(f.packets.at(-1),[1,Math.round(600*65535/800),32768]);
  assert.equal(f.packets.filter(([k])=>k===1).length,2);
});
