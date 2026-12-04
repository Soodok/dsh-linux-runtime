"use strict";

const area = document.getElementById("terminal");
const term = new Terminal({
    fontFamily: "monospace",
    fontSize: 14,
    cursorBlink: true,
    scrollback: 2000,
    theme: { background: "#101513", foreground: "#e7eeeb", cursor: "#82dcbb" }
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
