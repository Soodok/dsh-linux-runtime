param([Parameter(Mandatory = $true)][string]$Apk)

$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.IO.Compression
Add-Type -AssemblyName System.IO.Compression.FileSystem
$archive = [System.IO.Compression.ZipFile]::OpenRead((Resolve-Path -LiteralPath $Apk))
try {
    $entries = @($archive.Entries | ForEach-Object { $_.FullName })
} finally {
    $archive.Dispose()
}
$required = @(
    'assets/desktop/desktop_compat.c', 'assets/desktop/inputd.c', 'assets/desktop/x11frsrv.c',
    'assets/terminal/index.html', 'assets/terminal/xterm.js', 'assets/terminal/xterm.css',
    'assets/terminal/addon-fit.js', 'assets/terminal/xterm-LICENSE', 'assets/terminal/addon-fit-LICENSE',
    'assets/rootfs/arm64-v8a/alpine.tar', 'assets/rootfs/arm64-v8a/ubuntu.tar',
    'assets/rootfs/x86_64/alpine.tar', 'assets/rootfs/x86_64/ubuntu.tar',
    'assets/licenses/AGPL-3.0.txt', 'assets/licenses/LICENSE-NOTICE.txt', 'assets/licenses/NOTICE',
    'lib/arm64-v8a/libdsh_pty.so', 'lib/x86_64/libdsh_pty.so'
)
foreach ($entry in $required) {
    if ($entries -cnotcontains $entry) { throw "APK missing $entry" }
}
if ($entries -match '(^|/)(libtermux\.so|desktop_ids\.c)$') {
    throw 'APK contains an obsolete Termux or desktop asset'
}
Write-Output 'APK terminal, desktop and native assets verified'
