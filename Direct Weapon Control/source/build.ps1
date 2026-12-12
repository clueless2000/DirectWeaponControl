param(
    [string]$Zig = "zig"
)

$ErrorActionPreference = "Stop"

$scriptDir = Split-Path -Parent $MyInvocation.MyCommand.Path
$rootDir = Split-Path -Parent $scriptDir
$srcFile = Join-Path $scriptDir "direct_weapon_control.c"
$outDir = Join-Path $rootDir "native"
$outDll = Join-Path $outDir "direct_weapon_control.dll"

New-Item -ItemType Directory -Force -Path $outDir | Out-Null

$args = @(
    "cc",
    "-target", "x86_64-windows-gnu",
    "-shared",
    "-O2",
    "-DNDEBUG",
    "-Wall", "-Wextra", "-Werror",
    "-I", $scriptDir,
    "-o", $outDll,
    $srcFile,
    "-luser32",
    "-lkernel32"
)

& $Zig @args
if ($LASTEXITCODE -ne 0) {
    throw "Compilation failed with exit code $LASTEXITCODE"
}

Remove-Item -Force -ErrorAction SilentlyContinue (Join-Path $outDir "direct_weapon_control.lib"), (Join-Path $outDir "direct_weapon_control.pdb")

$info = Get-Item $outDll
Write-Output ("Built: {0} ({1} bytes)" -f $info.FullName, $info.Length)
