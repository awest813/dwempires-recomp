param(
    [string]$Game = "dw5e",
    [string]$WgpuVersion = "v29.0.1.1",
    [string]$SdlVersion = "2.30.11"
)
$ErrorActionPreference = "Stop"

$Root = (Resolve-Path (Join-Path $PSScriptRoot "..")).Path
$Generated = Join-Path $Root "generated\$Game"
$Out = Join-Path $Root "build\windows-$Game"
$WgpuDir = Join-Path $Root "third_party\wgpu-native-win64"
$SdlRoot = Join-Path $Root "third_party\sdl2-win64"
$SdlPrefix = Join-Path $SdlRoot "SDL2-$SdlVersion\x86_64-w64-mingw32"

if (-not (Test-Path $Generated)) {
    throw "Generated code folder not found: $Generated. Run scripts/port.sh $Game <iso> first."
}

if (-not (Test-Path (Join-Path $WgpuDir "include\webgpu\webgpu.h"))) {
    Write-Host "== fetching wgpu-native $WgpuVersion (windows-x86_64-gnu)"
    New-Item -ItemType Directory -Force -Path $WgpuDir | Out-Null
    $zip = Join-Path $WgpuDir "wgpu.zip"
    Invoke-WebRequest -Uri "https://github.com/gfx-rs/wgpu-native/releases/download/$WgpuVersion/wgpu-windows-x86_64-gnu-release.zip" -OutFile $zip
    Expand-Archive -Path $zip -DestinationPath $WgpuDir -Force
    Remove-Item $zip -Force
}

if (-not (Test-Path (Join-Path $SdlPrefix "include\SDL2\SDL.h"))) {
    Write-Host "== fetching SDL2 $SdlVersion (mingw)"
    New-Item -ItemType Directory -Force -Path $SdlRoot | Out-Null
    $zip = Join-Path $SdlRoot "sdl2.zip"
    Invoke-WebRequest -Uri "https://github.com/libsdl-org/SDL/releases/download/release-$SdlVersion/SDL2-devel-$SdlVersion-mingw.zip" -OutFile $zip
    Expand-Archive -Path $zip -DestinationPath $SdlRoot -Force
    Remove-Item $zip -Force
}

Write-Host "== configuring CMake ($Out)"
& cmake -S $Root -B $Out -G Ninja `
    -DCMAKE_BUILD_TYPE=Release `
    -DCMAKE_CXX_COMPILER=clang++ `
    "-DPS2_GENERATED=$($Generated -replace '\\','/')" `
    "-DPS2_WGPU_DIR=$($WgpuDir -replace '\\','/')" `
    "-DPS2_SDL2_DIR=$($SdlPrefix -replace '\\','/')"
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

Write-Host "== building ps2run.exe"
& ninja -C $Out ps2run
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

$SdlDll = Join-Path $SdlPrefix "bin\SDL2.dll"
if (Test-Path $SdlDll) { Copy-Item $SdlDll -Destination $Out -Force }
$WgpuDll = Join-Path $WgpuDir "lib\wgpu_native.dll"
if (Test-Path $WgpuDll) { Copy-Item $WgpuDll -Destination $Out -Force }

Write-Host ""
Write-Host "Built: $Out\ps2run.exe"
Write-Host "Play:  $Out\ps2run.exe games\$Game\disc\SLUS_213.98 --disc `"$Root\..\Dynasty Warriors 5 - Empires (USA)\Dynasty Warriors 5 - Empires (USA).iso`" --window --memcard $Game.ps2"
