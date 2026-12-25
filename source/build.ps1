param(
    [string]$Zig = "zig"
)

$ErrorActionPreference = "Stop"
$scriptDir = Split-Path -Parent $MyInvocation.MyCommand.Path
$projRoot  = Split-Path -Parent $scriptDir
$outDir    = Join-Path $projRoot "Realistic Tracer Extended\native"
$outDll    = Join-Path $outDir "realistic_tracer_ext.dll"
$srcFile   = Join-Path $scriptDir "realistic_tracer_ext.c"

if (-not (Test-Path $outDir)) {
    New-Item -ItemType Directory -Path $outDir -Force | Out-Null
}

$args = @(
    "cc",
    "-target", "x86_64-windows-gnu",
    "-shared",
    "-O2",
    "-Wall",
    "-Wextra",
    "-Werror",
    "-I", $scriptDir,
    $srcFile,
    "-o", $outDll,
    "-luser32",
    "-lkernel32"
)

& $Zig @args
if ($LASTEXITCODE -ne 0) {
    throw "Compilation failed with exit code $LASTEXITCODE"
}

$size = (Get-Item $outDll).Length
Write-Output "Built: $outDll ($size bytes)"
