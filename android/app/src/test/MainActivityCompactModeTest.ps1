param(
    [string]$Source = (Join-Path $PSScriptRoot '..\main\java\app\dsh\runtime\MainActivity.kt')
)

$ErrorActionPreference = 'Stop'
$text = Get-Content -Raw -LiteralPath $Source

function Assert-Contains([string]$needle, [string]$message) {
    if (-not $text.Contains($needle)) {
        throw $message
    }
}

Assert-Contains 'private lateinit var header: LinearLayout' 'The main header should be addressable for compact terminal mode'
Assert-Contains 'private lateinit var distros: LinearLayout' 'The distro bar should be addressable for compact terminal mode'
Assert-Contains 'private lateinit var modes: LinearLayout' 'The mode bar should be addressable for compact terminal mode'
Assert-Contains 'private lateinit var divider: View' 'The chrome divider should be addressable for compact terminal mode'
Assert-Contains 'private fun bootstrap()' 'MainActivity should prepare the bundled default rootfs on launch'
Assert-Contains 'store.install(selected, ::progress)' 'Startup preparation should use the local rootfs asset'
Assert-Contains 'private fun updateChromeVisibility()' 'MainActivity should centralize terminal chrome visibility'
Assert-Contains 'val visibility = View.GONE' 'The title and option chrome should remain hidden'
Assert-Contains 'header.visibility = visibility' 'The header should hide while the terminal is active'
Assert-Contains 'distros.visibility = visibility' 'The distro selector should hide while the terminal is active'
Assert-Contains 'modes.visibility = visibility' 'The mode selector should hide while the terminal is active'
Assert-Contains 'status.visibility = visibility' 'The status footer should hide while the terminal is active'
Assert-Contains 'private fun showRuntimeMenu()' 'The terminal should expose secondary actions from a compact menu'
Assert-Contains 'private fun showMcpDialog()' 'The compact runtime menu should expose MCP controls'
Assert-Contains 'McpForegroundService.ACTION_START' 'MainActivity should start MCP through the foreground service'
Assert-Contains 'MCP' 'The compact runtime menu should contain an MCP entry'
Assert-Contains 'setOnClickListener' 'MCP controls should be actionable'
Assert-Contains '.setTitle("DSH Linux")' 'The About dialog should use a plain application title'
Assert-Contains 'override fun onBackPressed()' 'Android back should remain an exit path for a hidden terminal chrome'

if ($text.Contains('chip("AGPL")')) {
    throw 'The main screen should not expose a dedicated AGPL button'
}

Write-Output 'MainActivity compact terminal checks passed'
