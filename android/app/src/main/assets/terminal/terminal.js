"use strict";

const area = document.getElementById("terminal");

// Termux 的观感源自三件事：等宽字体（含明显区分 0/O、1/l/I 的字形）、
// 偏暗的纯色背景 + 高对比前景、以及按 ANSI 顺序定义的 16 色面板。
// 这里照抄这三条，避免 xterm 默认配色那种「网页终端」的塑料感。
// Cascadia Mono 优先：它字形更紧凑、0 带斜杠、l 带尾巴，跟 Termux 默认观感最接近。
// DejaVu Sans Mono 作为回退（覆盖 Cascadia 缺的字符）。
// ★两个 family 名必须不同，见 terminal.css 里的说明。
const FONT_STACK = ['"DshMonoCascadia"', '"DshMonoDejaVu"', 'monospace'].join(", ");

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

// ---- 长按选择与复制（Termux 的手感）----
// xterm.js 的选区靠它自己的鼠标事件，WebView 里长按默认只剩「放大镜 + 系统菜单」。
// 这里开启 xterm 的 selection，并把长按映射成「先选中整行，再显示 Copy 按钮」。
term.options.selectionStyle = "fill";
try { term.options.macOptionClickForcesSelection = true; } catch (e) {}

const chip = document.getElementById("chip");

function currentSelection() {
    if (!term.hasSelection()) return "";
    return term.getSelection();
}

function hideChip() {
    if (chip) chip.classList.remove("show");
}

function showChip() {
    if (chip && currentSelection()) chip.classList.add("show");
}

if (chip) {
    chip.addEventListener("click", (event) => {
        event.preventDefault();
        event.stopPropagation();
        const text = currentSelection();
        if (text) Dsh.copy(session, text);
        hideChip();
        term.focus();
    });
}

// 长按：选中被按到的那一行，然后给用户一个明确的 Copy 入口。
let pressTimer = 0;
let pressRow = -1;
area.addEventListener("pointerdown", (event) => {
    const rect = area.getBoundingClientRect();
    const cellH = rect.height / Math.max(term.rows, 1);
    pressRow = Math.floor((event.clientY - rect.top) / cellH);
    pressTimer = window.setTimeout(() => {
        if (pressRow >= 0) {
            const start = term.buffer.active.viewportY + pressRow;
            term.selectLines(start, start);
            showChip();
        }
    }, 450);
}, { passive: true });

["pointerup", "pointercancel", "pointermove"].forEach((name) => {
    area.addEventListener(name, () => {
        if (pressTimer) { window.clearTimeout(pressTimer); pressTimer = 0; }
    }, { passive: true });
});

// 点空白处（不是在选区内）收起 Copy 按钮。
area.addEventListener("click", () => {
    if (!currentSelection()) hideChip();
}, { passive: true });

// 键盘选中/复制快捷键也接上，外接键盘或 adb 输入时可用。
term.attachCustomKeyEventHandler((event) => {
    if (event.type !== "keydown") return true;
    const mod = event.ctrlKey || event.metaKey;
    if (mod && event.key.toLowerCase() === "c" && term.hasSelection()) {
        Dsh.copy(session, term.getSelection());
        return false;
    }
    if (mod && event.key.toLowerCase() === "a") {
        term.selectAll();
        showChip();
        return false;
    }
    if (event.key === "Escape") {
        term.clearSelection();
        hideChip();
    }
    return true;
});

function terminalCopy() {
    if (term.hasSelection()) Dsh.copy(session, term.getSelection());
    term.clearSelection();
    hideChip();
    term.focus();
}

Dsh.ready();