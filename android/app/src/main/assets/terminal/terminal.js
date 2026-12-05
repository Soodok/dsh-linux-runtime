"use strict";

const area = document.getElementById("terminal");

// Termux 的观感源自三件事：等宽字体（含明显区分 0/O、1/l/I 的字形）、
// 偏暗的纯色背景 + 高对比前景、以及按 ANSI 顺序定义的 16 色面板。
// 这里照抄这三条，避免 xterm 默认配色那种「网页终端」的塑料感。
const FONT_STACK = [
    '"JetBrains Mono"',
    '"Fira Code"',
    '"Roboto Mono"',
    '"Droid Sans Mono"',
    '"DejaVu Sans Mono"',
    'monospace',
].join(", ");

const term = new Terminal({
    fontFamily: FONT_STACK,
    fontSize: 14,
    fontWeight: "400",
    fontWeightBold: "700",
    lineHeight: 1.15,
    letterSpacing: 0,
    cursorBlink: true,
    cursorStyle: "bar",
    scrollback: 5000,
    allowProposedApi: true,
    drawBoldTextInBrightColors: true,
    theme: {
        background: "#000000",
        foreground: "#e5e5e5",
        cursor: "#e5e5e5",
        cursorAccent: "#000000",
        selectionBackground: "#3a3a3a",
        black: "#000000",
        red: "#cd0000",
        green: "#00cd00",
        yellow: "#cdcd00",
        blue: "#5c5cff",
        magenta: "#cd00cd",
        cyan: "#00cdcd",
        white: "#e5e5e5",
        brightBlack: "#7f7f7f",
        brightRed: "#ff0000",
        brightGreen: "#00ff00",
        brightYellow: "#ffff00",
        brightBlue: "#5c5cff",
        brightMagenta: "#ff00ff",
        brightCyan: "#00ffff",
        brightWhite: "#ffffff",
    },
});
const fit = new FitAddon.FitAddon();
let session = 0;
let ctrl = false;
let alt = false;

term.loadAddon(fit);
term.open(area);

function resizeTerminal() {
    if (area.clientWidth && area.clientHeight) fit.fit();
    if (session) Dsh.resize(session, term.rows, term.cols);
}
new ResizeObserver(resizeTerminal).observe(area);
term.onResize(({ rows, cols }) => { if (session) Dsh.resize(session, rows, cols); });
function terminalText(text, nativeCtrl = false, nativeAlt = false) {
    if (!session) return;
    if ((ctrl || nativeCtrl) && text.length === 1) {
        const code = text.toUpperCase().charCodeAt(0);
        if (code >= 64 && code <= 95) text = String.fromCharCode(code & 31);
        else if (text === " ") text = "\x00";
    }
    Dsh.input(session, (alt || nativeAlt ? "\x1b" : "") + text);
    ctrl = alt = false;
    Dsh.modifiers(session, ctrl, alt);
}
term.onData((text) => terminalText(text));
area.addEventListener("pointerup", () => term.focus());

function terminalStart(id) {
    session = id;
    ctrl = alt = false;
    Dsh.modifiers(session, ctrl, alt);
    term.reset();
    resizeTerminal();
    term.focus();
    Dsh.attached(id);
}

function terminalWrite(id, encoded) {
    if (id !== session) return;
    const bytes = Uint8Array.from(atob(encoded), (character) => character.charCodeAt(0));
    term.write(bytes, () => Dsh.rendered(id));
}

function terminalKey(key, nativeCtrl = false, nativeAlt = false, shift = false) {
    if (key === "ctrl") ctrl = !ctrl;
    else if (key === "alt") alt = !alt;
    else if (key === "Escape" || key === "Tab") {
        Dsh.input(session, (alt ? "\x1b" : "") + (key === "Escape" ? "\x1b" : "\t"));
        ctrl = alt = false;
    } else {
        const letter = { Up: "A", Down: "B", Right: "C", Left: "D" }[key];
        const modifier = 1 + (shift ? 1 : 0) + (alt || nativeAlt ? 2 : 0) + (ctrl || nativeCtrl ? 4 : 0);
        const prefix = modifier > 1 ? "\x1b[1;" + modifier :
            (term.modes.applicationCursorKeysMode ? "\x1bO" : "\x1b[");
        Dsh.input(session, prefix + letter);
        ctrl = alt = false;
    }
    Dsh.modifiers(session, ctrl, alt);
    term.focus();
}

function terminalFocus() { term.focus(); }
function terminalPaste(text) { term.paste(text); term.focus(); }
function terminalCopy() {
    if (term.hasSelection()) Dsh.copy(session, term.getSelection());
    term.focus();
}

Dsh.ready();
