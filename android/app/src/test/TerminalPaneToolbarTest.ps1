param(
    [string]$Source = (Join-Path $PSScriptRoot '..\main\java\app\dsh\runtime\TerminalPane.kt')
)

$ErrorActionPreference = 'Stop'
$text = Get-Content -Raw -LiteralPath $Source

function Assert-Contains([string]$needle, [string]$message) {
    if (-not $text.Contains($needle)) {
        throw $message
    }
}

Assert-Contains 'HorizontalScrollView' 'The terminal toolbar must remain horizontally scrollable'
Assert-Contains 'private fun keyButton(' 'Terminal keys must use the compact key-button style'
Assert-Contains 'RippleDrawable' 'Terminal keys need a touch ripple'
Assert-Contains 'StateListDrawable' 'Modifier keys need a selected-state background'
Assert-Contains 'setSingleLine(true)' 'Terminal key labels must stay on one line'
Assert-Contains 'addView(toolbar, LayoutParams(LayoutParams.MATCH_PARENT, dp(40)))' 'The terminal toolbar should stay short'
Assert-Contains 'textSize = 11f' 'Terminal shortcut labels should stay compact'
Assert-Contains 'height = dp(32)' 'Terminal shortcut buttons should stay compact'
Assert-Contains 'tooltipText' 'Copy and paste need touch-target descriptions'
Assert-Contains '"Ctrl" to "ctrl"' 'Ctrl key is missing'
Assert-Contains '"Alt" to "alt"' 'Alt key is missing'
Assert-Contains '"Esc" to "Escape"' 'Escape key is missing'
Assert-Contains '"Tab" to "Tab"' 'Tab key is missing'
Assert-Contains '"\u2190" to "Left"' 'Left arrow key is missing'
Assert-Contains '"\u2191" to "Up"' 'Up arrow key is missing'
Assert-Contains '"\u2193" to "Down"' 'Down arrow key is missing'
Assert-Contains '"\u2192" to "Right"' 'Right arrow key is missing'
Assert-Contains 'keyButton("Copy"' 'Copy key is missing'
Assert-Contains 'keyButton("Paste"' 'Paste key is missing'

if ($text.Contains('private fun button(')) {
    throw 'The old default Android Button helper is still used'
}

Write-Output 'Terminal toolbar source checks passed'
