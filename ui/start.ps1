param(
    [switch]$NoBrowser,
    [int]$Port = 8787
)

$ErrorActionPreference = "Stop"
$Root = Split-Path -Parent (Split-Path -Parent $MyInvocation.MyCommand.Path)
Set-Location $Root

if (-not (Get-Command node -ErrorAction SilentlyContinue)) {
    Write-Error "Node.js not found. Please install Node.js 18+ from https://nodejs.org/ and try again."
    exit 1
}

if (-not (Test-Path "$Root\lixian.exe")) {
    Write-Host "lixian.exe not found, building with build_win.ps1..."
    & powershell -ExecutionPolicy Bypass -File "$Root\build_win.ps1"
}

if (-not $env:PORT) {
    $env:PORT = "$Port"
}
if ($NoBrowser) {
    $env:LIXIAN_OPEN_BROWSER = "0"
} else {
    $env:LIXIAN_OPEN_BROWSER = "1"
}

node "$Root\ui\server.mjs"
