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

// 复制入口改由原生侧的操作条承担（TerminalPane.selectionBar），页面只负责
// 告诉它「现在有没有选区」。页面内的浮动气泡压不住 xterm 的事件，点不中。
function notifySelection() {
    if (window.Dsh && Dsh.selectionChanged) {
        try { Dsh.selectionChanged(term.hasSelection()); } catch (e) {}
    }
}

function hideChip() {
    if (chip) chip.classList.remove("show");
    notifySelection();
}

function showChip() {
    if (chip && currentSelection()) chip.classList.add("show");
    notifySelection();
}

// 复制的唯一入口：用记录的���围重建选区，再读取。
function selectionText() {
    if (lastRange) applyRange(lastRange.from, lastRange.to);
    return term.getSelection();
}

// 复制结果由原生侧收尾：成功则收起操作条，失败弹 Toast（见 TerminalPane
// 的 reportCopied）。页面不再自绘气泡 —— 浮动 div 压不住 xterm 的事件，
// 点不中且会重复出现两个 Copy 入口。
function terminalCopied(ok, length) {
    if (ok && !selecting) { term.clearSelection(); hideChip(); }
}

// 手势选择（v0.1.27）：长按进入选择模式，**继续拖动即可扩选**，松手保留。
//
// 原实现是 term.selectLines(start, start) —— 起止传同一行，所以只能选中一行，
// 长按后拖动也不会扩选。用户反馈「只能单行复制」就是这个原因。
// Termux 的手感是：长按选中单词/整行，拖动扩到任意范围，所以这里按行+列算。
let pressTimer = 0;
let selecting = false;
// 手势结束后的那一次 click 必须忽略：pointerup 已经把 selecting 置回 false，
// 紧接着浏览器又派发 click，若不屏蔽就会立刻把刚选好的多行清掉 —— 表现为
//「拖动时明明高亮了，一松手就没了」。
let suppressNextClick = false;
// ★这三个必须在模块作用域声明（v0.1.27）。
//   文件顶部是 "use strict"，先前直接在 handler 里给未声明的 pressX/pressY
//   赋值 → ReferenceError → 整个 pointerdown 处理器抛错 → 长按定时器根本没建立。
//   症状是「长按完全没反应」，但控制台只有一行异常，很容易被误当成手势没触发。
let pressX = 0;
let pressY = 0;
let anchor = null;      // { col, row }，row 为 buffer 绝对行号
let anchorCell = null;  // 用于判定「拖动距离是否够」，避免轻触误触发
let moved = false;      // 长按之后有没有真的拖过
// 我们自己记一份选区范围。xterm 的 selection 会被它自己的点击/滚动逻辑清掉，
// 只信 term.getSelection() 会在某些时序下拿到「只剩一格」的旧状态
// （实测：拖了 4 行，复制出来只有 1 行半）。复制时先按这份范围重建再读。
let lastRange = null;

function cellAt(event) {
    // 以 .xterm-screen 为基准最准：它正好覆盖字符网格，不含右上内边距。
    const el = term.element ? (term.element.querySelector(".xterm-screen") || term.element) : area;
    const rect = el.getBoundingClientRect();
    const cellW = rect.width / Math.max(term.cols, 1);
    const cellH = rect.height / Math.max(term.rows, 1);
    let col = Math.floor((event.clientX - rect.left) / cellW);
    let row = Math.floor((event.clientY - rect.top) / cellH);
    col = Math.max(0, Math.min(term.cols - 1, col));
    row = Math.max(0, Math.min(term.rows - 1, row));
    return { col: col, row: term.buffer.active.viewportY + row };
}

// 某一行的末尾单元格（用于「长按选整行」）。
function lineEnd(row) {
    const line = term.buffer.active.getLine(row);
    const len = line ? line.length : 0;
    return { col: Math.max(0, Math.min(term.cols - 1, len)), row: row };
}

// 把两个单元格换算成 xterm 的 select(col, row, length)。
// 跨行时逐行累加行宽，再 +1 表示换行符（与 xterm 的文本模型一致）。
function applyRange(from, to) {
    let a = from, b = to;
    if (a.row > b.row || (a.row === b.row && a.col > b.col)) { const t = a; a = b; b = t; }
    let length = b.col - a.col;
    for (let r = a.row; r < b.row; r++) {
        // 空行 line.length = 0，只计换行符那 1 位（与 xterm 的 SelectionModel
        // 逐步消耗 maxLength 的算法一致；早期用 Math.max(len,1) 会多算一位，
        // 跨空行时选区比手指位置长一行）。
        const line = term.buffer.active.getLine(r);
        length += (line ? line.length : term.cols) + 1;
    }
    term.select(a.col, a.row, Math.max(1, length));
}

// ★把合成的鼠标事件交给 xterm 自己处理（v0.1.27）。
//
// 早先是自己用 getBoundingClientRect() 除以行列数算单元格，但终端上方还有
// 状态栏/提示行、字体行高也不是整数像素，换算出来的行号一路偏 —— 实测
// 拖 6 行只选中 1~2 行。xterm 的 SelectionService 本来就按它自己的字符网格
// 算坐标，直接把 MouseEvent 派发给它，坐标永远是对的，还自带跨行/换行符处理。
function xtermNode() {
    return (term.element && term.element.querySelector(".xterm-screen")) || term.element || area;
}

// x/y 直接就是**视口坐标**（与 pointer 事件的 clientX/clientY 同源）。
// 早先在调用处先减去 area 的偏移、这里再加节点偏移 —— 两套基准混用，
// 算出来的位置整体偏上，所以拖了 6 行只选中第一行。
function dispatchMouse(type, x, y, buttons) {
    const node = xtermNode();
    if (!node) return;
    node.dispatchEvent(new MouseEvent(type, {
        bubbles: true, cancelable: true, view: window,
        clientX: x, clientY: y, screenX: x, screenY: y,
        button: 0, buttons: buttons, detail: 1,
    }));
}

area.addEventListener("pointerdown", (event) => {
    selecting = false;
    pressX = event.clientX;
    pressY = event.clientY;
    moved = false;
    pressTimer = window.setTimeout(() => {
        selecting = true;
        // 先让 xterm 自己算「按到哪个单元格」——它的坐标换算才是准的。
        dispatchMouse("mousedown", pressX, pressY, 1);
        // 再用它算出的行号把整行补齐（长按不拖也能拿到完整一行）。
        // cellAt() 的自算行号在真实设备上偏一行（状态栏/提示行高度不是整数格），
        // 这里只信 xterm 的结果。
        const pos = term.getSelectionPosition && term.getSelectionPosition();
        const row = (pos && typeof pos.startRow === "number")
            ? pos.startRow
            : cellAt(event).row;
        anchor = { col: 0, row: row };
        lastRange = { from: anchor, to: lineEnd(row) };
        applyRange(lastRange.from, lastRange.to);
        showChip();
        if (window.Dsh && Dsh.vibrate) { try { Dsh.vibrate(15); } catch (e) {} }
    }, 450);
}, { passive: true });

area.addEventListener("pointermove", (event) => {
    if (selecting) {
        event.preventDefault();
        moved = true;
        // 用自算单元格扩选（实测这条路径在真机/模拟器上都能稳定画出多行高亮；
        // 反过来把合成 MouseEvent 丢给 xterm 的 SelectionService 时，它只认
        // 第一下 mousedown 的位置，mousemove 不扩 —— 试过，不行）。
        const to = cellAt(event);
        lastRange = { from: anchor, to: to.row === anchor.row ? lineEnd(to.row) : to };
        applyRange(lastRange.from, lastRange.to);
        showChip();
        return;
    }
    if (pressTimer) { window.clearTimeout(pressTimer); pressTimer = 0; }
}, { passive: false });

["pointerup", "pointercancel"].forEach((name) => {
    area.addEventListener(name, (event) => {

        if (pressTimer) { window.clearTimeout(pressTimer); pressTimer = 0; }
        if (selecting) {
            const finger = cellAt(event);
            const to = (!moved || finger.row === anchor.row) ? lineEnd(finger.row) : finger;
            lastRange = { from: anchor, to: to };
            applyRange(lastRange.from, lastRange.to);
            showChip();          // 松手后保留选区与 Copy 气泡
            suppressNextClick = true;
            // ★xterm 自己在 pointerup/click 里会清选区（它的 SelectionService 把
            //   不带拖动的抬起当成「点一下」）。只屏蔽 DOM 的 click 拦不住它，
            //   必须等它那轮处理跑完再把选区补回去。
            requestAnimationFrame(() => {
                if (lastRange) applyRange(lastRange.from, lastRange.to);
                showChip();
            });
        }
        selecting = false;
    }, { passive: true });
});

// 单击（不是长按进入的选择手势）：如果已有选区就清掉，回到正常输入。
// 原实现只在「没有选区」时隐藏气泡，于是选完之后点屏幕任何地方选区都不消失，
// 用户会以为卡住 —— 这也是「缺陷比较多」的一部分。
area.addEventListener("click", () => {
    if (selecting) return;          // 手势还没结束，交给 pointerup
    if (suppressNextClick) {        // 刚结束的选择手势 → 这次 click 不算「点击空白」
        suppressNextClick = false;
        return;
    }
    if (term.hasSelection()) {
        term.clearSelection();
        hideChip();
    } else {
        hideChip();
    }
    term.focus();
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

// 原生操作条的 All / ✕ 按钮（见 TerminalPane.selectionBar）。
function terminalSelectAll() {
    term.selectAll();
    showChip();
    term.focus();
}

function terminalClearSelection() {
    term.clearSelection();
    hideChip();
    term.focus();
}

function terminalCopy() {
    const text = selectionText();
    if (text) Dsh.copy(session, text);
    else hideChip();
    term.focus();
}

Dsh.ready();