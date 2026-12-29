# jugar_windows.ps1 - lanza Payback 3 recompilado en Windows (x86-64, llvm-mingw).
#
# Uso:
#   .\scripts\jugar_windows.ps1                 (sin limite de tiempo, con audio y cache)
#   .\scripts\jugar_windows.ps1 -Segundos 60    (prueba corta)
#   .\scripts\jugar_windows.ps1 -Traza          (activa la traza T*.txt en OUT)
#   .\scripts\jugar_windows.ps1 -LimpiarCache   (borra la cache de mips/BC7)
#
# Los datos de ejecucion (data, ext, cache, y out) van a
# %LOCALAPPDATA%\payback3-win. Los ajustes y la radio van a F7 junto al juego.

param(
    [int]$Segundos = 86400,
    [switch]$Traza,
    [switch]$LimpiarCache
)

$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $PSScriptRoot
$toolchain = if ($env:PB3_TOOLCHAIN) { $env:PB3_TOOLCHAIN } else { "F:\Payback3-PC\llvm-mingw-20261215-ucrt-x86_64" }

$env:Path = (Join-Path $toolchain "bin") + ";" +`
    (Join-Path $root "third_party\win\SDL3\SDL3-3.4.22\x86_64-w64-mingw32\bin") + ";" +`
    (Join-Path $root "third_party\win\install\bin") + ";" + $env:Path

$version = "3.0.6"
$build = "build-$version"
$extraido = Join-Path $root "analysis\$version\ext"
$exe = Join-Path $root "$build\pb3_m4.exe"
$so = Join-Path $extraido "split_config.arm64_v8a\lib\arm64-v8a\libpayback3.so"
$bionic = Join-Path $root "build-comun\bionic\libbionic.so"
$assets = Join-Path $extraido "base\assets"

$faltan = @($exe, $so, $bionic, $assets) | Where-Object { -not (Test-Path $_) }
if ($faltan) {
    Write-Host "Faltan ficheros para ejecutar el juego:"
    $faltan | ForEach-Object { Write-Host "  $_" }
    Write-Host "Prepara los APK de Play Store de Payback 3 $version y compila el port."
    Write-Host "cmake --build $build --parallel 3 --target pb3_m4 pb3_cache"
    exit 1
}

$run = Join-Path $env:LOCALAPPDATA "payback3-win"
$dirs = @{
    out  = Join-Path $run "out"
    data = Join-Path $run "data"
    ext  = Join-Path $run "ext"
    cache = Join-Path $run "cache"
}
if ($LimpiarCache) {
    foreach ($d in @($dirs.out, $dirs.cache)) { if (Test-Path $d) { Remove-Item -Recurse -Force $d } }
}
foreach ($d in $dirs.Values) { New-Item -ItemType Directory -Force -Path $d | Out-Null }

if (-not $env:PB3_CONFIG) {
    $custom = Join-Path $root "F7"
    New-Item -ItemType Directory -Force -Path (Join-Path $custom "Radio") | Out-Null
    foreach ($name in @("port.toml", "port.toml.f7", "radio-posicion", "radio-posicion.f7")) {
        $previous = Join-Path $run $name
        $target = Join-Path $custom $name
        if ((Test-Path -LiteralPath $previous -PathType Leaf) -and -not (Test-Path -LiteralPath $target)) {
            Copy-Item -LiteralPath $previous -Destination $target
        }
    }
    $env:PB3_CONFIG = Join-Path $custom "port.toml"
}
$env:PB3_DATA = $dirs.data
$env:PB3_EXT = $dirs.ext
$env:PB3_CACHE = $dirs.cache
# Una captura al principio (la cadencia de capturas no se usa para jugar).
$env:PB3_SHOT_EVERY = "1000000000"
if ($Traza) {
    Remove-Item Env:PB3_NOTRACE -ErrorAction SilentlyContinue
} else {
    $env:PB3_NOTRACE = "1"
}
Remove-Item Env:PB3_STOP -ErrorAction SilentlyContinue
$env:PB3_PAUSE = "0"
$env:PB3_AUDIO = "1"

$duracion = if ($Segundos -lt 86400) { "$Segundos s" } else { "sin limite (cierra la ventana para salir)" }
Write-Host "Payback 3 UP - Windows"
Write-Host "  datos/cache : $run"
Write-Host "  capturas    : $($dirs.out)"
Write-Host "  config      : $env:PB3_CONFIG (si no existe se usan los valores por defecto)"
Write-Host "  duracion    : $duracion"
Write-Host ""

& $exe $so $bionic $assets $dirs.out $Segundos
exit $LASTEXITCODE
