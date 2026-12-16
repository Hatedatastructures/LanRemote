'use strict';
// Feed the shipped WebView script with generated chunks. No terminal, shell or clipboard is opened.
const Test = require('node:test');
const Assert = require('node:assert/strict');
const Fs = require('node:fs');
const Path = require('node:path');
const Vm = require('node:vm');

const Source = Fs.readFileSync(Path.resolve(__dirname, '../../../Apps/CrossPlatform/assets/terminal/terminal.js'), 'utf8');

function TerminalFixture(Native) {
  const Operations = [], Messages = [];
  class ByteArray extends Uint8Array {
    static fromBase64 = Native ? (Value) => new ByteArray(Buffer.from(Value, 'base64')) : undefined;
  }
  class Terminal {
    parser = {registerOscHandler() {}};
    loadAddon() {}
    open() {}
    onData() {}
    onResize() {}
    reset() { Operations.push('reset'); }
    write(Data, Done) { Operations.push({Data, Done}); }
  }
  const Window = {addEventListener() {}};
  Vm.runInNewContext(Source, {
    Uint8Array: ByteArray, atob, window: Window,
    TerminalUi: {postMessage: Data => Messages.push(JSON.parse(Data))},
    Terminal, document: {getElementById: () => ({})},
    FitAddon: {FitAddon: class {fit() {}}}, SearchAddon: {SearchAddon: class {}},
    ResizeObserver: class {observe() {}},
  });
  Assert.equal(Messages.shift().type, 'ready');
  return {Window, Operations, Messages};
}

for (const Native of [true, false]) {
  Test('terminal output preserves bytes, reset ordering and deferred acknowledgements, native=' + Native, () => {
    const {Window, Operations, Messages} = TerminalFixture(Native);
    let Seed = 0x4c525752;
    const Chunks = [];
    for (const Size of [0,1,2,3,4,5,63,64,65,255,256,257,4095,4096,4097,32768,65536]) {
      const Plain = Buffer.alloc(Size);
      for (let I = 0; I < Size; ++I) {
        Seed = (Math.imul(1664525, Seed) + 1013904223) >>> 0;
        Plain[I] = Seed >>> 24;
      }
      for (const Reset of [false,true]) {
        Window.RenderOutput(Plain.toString('base64'), Reset);
        if (Reset) Assert.equal(Operations.shift(), 'reset');
        Chunks.push([Plain,Operations.shift()]);
        Assert.equal(Operations.length, 0);
      }
    }
    Assert.equal(Messages.length, 0);
    for (const [Plain,Chunk] of Chunks) {
      Assert.deepEqual(Buffer.from(Chunk.Data), Plain);
      Chunk.Done();
      Assert.deepEqual(Messages.shift(), {type:'rendered',value:true});
      Assert.equal(Messages.length, 0);
    }
  });
}
