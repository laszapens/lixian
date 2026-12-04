param(
    [int]$HL = 512,
    [switch]$NoPext,
    [string]$Out = "lixian.exe"
)

$ErrorActionPreference = "Stop"
$Root = Split-Path -Parent $MyInvocation.MyCommand.Path
Set-Location $Root

$Clang = (Get-Command clang -ErrorAction SilentlyContinue).Source
$ClangXX = (Get-Command clang++ -ErrorAction SilentlyContinue).Source
if (-not $ClangXX) {
    $rocm = "C:\Program Files\AMD\ROCm\6.4\bin"
    if (Test-Path "$rocm\clang++.exe") {
        $Clang = "$rocm\clang.exe"
        $ClangXX = "$rocm\clang++.exe"
    } else {
        throw "clang++ not found in PATH. Install LLVM/Clang or AMD ROCm LLVM toolchain."
    }
}

New-Item -ItemType Directory -Force -Path "build_win" | Out-Null

$ArchFlags = @("-march=native")
if (-not $NoPext) { $ArchFlags += "-DLIXIAN_USE_PEXT" }

Write-Host "Building Lixian 2.0 ($Out) with HL=$HL using $ClangXX ..."
& $Clang -std=c11 -O3 @ArchFlags -DNDEBUG -D_CRT_SECURE_NO_WARNINGS `
    -Isrc/third_party/fathom -c src/third_party/fathom/tbprobe.c -o build_win/tbprobe.obj
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

$CppSources = @(
    "src/bitboard.cpp",
    "src/position.cpp",
    "src/movegen.cpp",
    "src/eval.cpp",
    "src/nnue.cpp",
    "src/search.cpp",
    "src/book.cpp",
    "src/tbprobe_glue.cpp",
    "src/uci.cpp",
    "src/third_party/fathom/tb_glue.cpp"
)

& $ClangXX -std=c++20 -O3 @ArchFlags "-DLIXIAN_HL=$HL" -DNDEBUG -D_CRT_SECURE_NO_WARNINGS `
    -Isrc -Isrc/third_party/fathom @CppSources build_win/tbprobe.obj -o $Out
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

Write-Host "Built $Out successfully!"
Get-Item $Out | Select-Object Name, Length, LastWriteTime
