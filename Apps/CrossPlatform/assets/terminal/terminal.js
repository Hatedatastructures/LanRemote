'use strict';

// VS Code + GitHub Primer 完整 16 色 ANSI 调色板（确保感知等亮与 ≥4.5 对比度）
const DarkTheme = {
  background: '#0b0f17',
  foreground: '#e6edf3',
  cursor: '#38bdf8',
  cursorAccent: '#0b0f17',
  selectionBackground: 'rgba(56, 189, 248, 0.28)',
  selectionInactiveBackground: 'rgba(148, 163, 184, 0.20)',
  black: '#484f58',
  red: '#ff7b72',
  green: '#3fb950',
  yellow: '#d29922',
  blue: '#58a6ff',
  magenta: '#bc8cff',
  cyan: '#39c5cf',
  white: '#b1bac4',
  brightBlack: '#6e7681',
  brightRed: '#ffa198',
  brightGreen: '#56d364',
  brightYellow: '#e3b341',
  brightBlue: '#79c0ff',
  brightMagenta: '#d2a8ff',
  brightCyan: '#56d4dd',
  brightWhite: '#f0f6fc',
};

const LightTheme = {
  background: '#ffffff',
  foreground: '#1f2328',
  cursor: '#0969da',
  cursorAccent: '#ffffff',
  selectionBackground: 'rgba(9, 105, 218, 0.22)',
  selectionInactiveBackground: 'rgba(140, 149, 159, 0.20)',
  black: '#24292f',
  red: '#cf222e',
  green: '#116329',
  yellow: '#4d2d00',
  blue: '#0969da',
  magenta: '#8250df',
  cyan: '#1b7c83',
  white: '#6e7781',
  brightBlack: '#57606a',
  brightRed: '#a40e26',
  brightGreen: '#1a7f37',
  brightYellow: '#633c01',
  brightBlue: '#218bff',
  brightMagenta: '#a475f9',
  brightCyan: '#3192aa',
  brightWhite: '#8c959f',
};

const Screen = new Terminal({
  scrollback: 10000,
  screenReaderMode: false,
  fontSize: 13.5,
  lineHeight: 1.28,
  letterSpacing: 0,
  fontWeight: '400',
  fontWeightBold: '600',
  fontFamily: "'Cascadia Mono','JetBrains Mono','SF Mono','Consolas','Sarasa Mono SC',ui-monospace,monospace",
  cursorStyle: 'bar',
  cursorWidth: 2,
  cursorBlink: true,
  minimumContrastRatio: 4.5,
  smoothScrollDuration: 90,
  scrollSensitivity: 1.6,
  fastScrollSensitivity: 5,
  macOptionIsMeta: true,
  rightClickSelectsWord: true,
  allowProposedApi: false,
  theme: DarkTheme,
});

const Fit = new FitAddon.FitAddon();
const Search = new SearchAddon.SearchAddon();
Screen.loadAddon(Fit);
Screen.loadAddon(Search);
Screen.open(document.getElementById('screen'));

function Report(Type, Value) {
  TerminalUi.postMessage(JSON.stringify({ type: Type, value: Value }));
}

// 阻止不安全 OSC 8 外链，同时把 OSC 52 剪贴板写入直接桥接到系统剪贴板
Screen.parser.registerOscHandler(8, () => true);
Screen.parser.registerOscHandler(52, Data => {
  const Sep = Data.indexOf(';');
  if (Sep < 0) return true;
  const Payload = Data.slice(Sep + 1);
  if (!Payload || Payload === '?') return true;
  try {
    const Raw = Uint8Array.from(atob(Payload), Ch => Ch.charCodeAt(0));
    const Text = new TextDecoder('utf-8', { fatal: false }).decode(Raw);
    if (Text) Report('clipboard', Text);
  } catch (_) {}
  return true;
});

Screen.onData(Data => Report('input', Data));
Screen.onResize(({ cols, rows }) => Report('resize', [cols, rows]));

// 滞回防抖：避免软键盘弹起或旋转过渡期频繁触发 PTY 尺寸抖动
let ResizeTimer = 0;
function ScheduleFit() {
  if (ResizeTimer) clearTimeout(ResizeTimer);
  ResizeTimer = setTimeout(() => {
    ResizeTimer = 0;
    try { Fit.fit(); } catch (_) {}
  }, 55);
}
const ScreenObserver = new ResizeObserver(ScheduleFit);
const ScreenEl = document.getElementById('screen');
if (ScreenEl) ScreenObserver.observe(ScreenEl);

window.DisposeTerminal = () => {
  if (ResizeTimer) { clearTimeout(ResizeTimer); ResizeTimer = 0; }
  try { ScreenObserver.disconnect(); } catch (_) {}
  try { Screen.dispose(); } catch (_) {}
};
window.addEventListener('pagehide', window.DisposeTerminal);

window.RenderOutput = (Encoded, Reset) => {
  if (Reset) Screen.reset();
  // Dart sends standard base64. Keep one owned byte array until xterm finishes the write.
  let Bytes;
  if (typeof Uint8Array.fromBase64 === 'function') {
    Bytes = Uint8Array.fromBase64(Encoded);
  } else {
    const Raw = atob(Encoded);
    Bytes = new Uint8Array(Raw.length);
    for (let I = 0; I < Raw.length; ++I) Bytes[I] = Raw.charCodeAt(I);
  }
  Screen.write(Bytes, () => Report('rendered', true));
};

window.FindText = (Query, Back) =>
  Back ? Search.findPrevious(Query) : Search.findNext(Query);

window.Appearance = (Size, Dark) => {
  const Palette = Dark ? DarkTheme : LightTheme;
  Screen.options.fontSize = Size;
  Screen.options.theme = Palette;
  document.documentElement.style.backgroundColor = Palette.background;
  document.body.style.backgroundColor = Palette.background;
  Fit.fit();
};

window.Selection = () => Screen.getSelection();
window.FocusTerminal = () => Screen.focus();

Fit.fit();
Report('ready', [Screen.cols, Screen.rows]);
