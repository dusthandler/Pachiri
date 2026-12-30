# -Prueba: builds a separate program called PachiriPrueba in build\prueba, to try installing, updating and
# uninstalling without touching the Pachiri you use
param([switch]$Prueba)
$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $MyInvocation.MyCommand.Path
$buildDir = Join-Path $root "build"
$define = ""
if ($Prueba) {
    $buildDir = Join-Path $buildDir "prueba"
    $define = "/DPACHIRI_TEST_BUILD"
}
New-Item -ItemType Directory -Path $buildDir -Force | Out-Null

# 1. Generate icon if missing
$icoPath = Join-Path $root "res\pachiri.ico"
if (-not (Test-Path $icoPath)) {
    python (Join-Path $root "res\make_icon.py")
}

# 2. Locate MSVC: any Visual Studio 2017+ edition (Community, Professional, Build Tools...) with the C++ tools
$vcvars = $null
$vswhere = Join-Path ${env:ProgramFiles(x86)} "Microsoft Visual Studio\Installer\vswhere.exe"
if (Test-Path $vswhere) {
    $vsPath = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath | Select-Object -First 1
    if ($vsPath) {
        $candidate = Join-Path $vsPath "VC\Auxiliary\Build\vcvars64.bat"
        if (Test-Path $candidate) { $vcvars = $candidate }
    }
}
if (-not $vcvars) {
    $known = @(
        "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat",
        "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat",
        "C:\Program Files\Microsoft Visual Studio\2022\Professional\VC\Auxiliary\Build\vcvars64.bat",
        "C:\Program Files\Microsoft Visual Studio\2022\Enterprise\VC\Auxiliary\Build\vcvars64.bat"
    )
    $vcvars = $known | Where-Object { Test-Path $_ } | Select-Object -First 1
}
if (-not $vcvars) {
    throw "No se encontro Visual Studio con las herramientas de C++ (vcvars64.bat). Instala 'Build Tools para Visual Studio' con 'Desarrollo para el escritorio con C++'."
}

# 3. Dependencies: video engine (libmpv, loaded only when a video is opened), the fallback Vulkan loader and LibRaw
$mpvDir = Join-Path $root "third_party\mpv"
$vkDir = Join-Path $root "third_party\vulkan"
$rawSrc = Join-Path $root "third_party\libraw\LibRaw-0.22.3"
if (-not (Test-Path (Join-Path $mpvDir "include\mpv\client.h")) -or -not (Test-Path (Join-Path $mpvDir "libmpv-2.dll")) -or
    -not (Test-Path (Join-Path $vkDir "vulkan-1.dll")) -or -not (Test-Path (Join-Path $rawSrc "libraw\libraw.h"))) {
    Write-Host "Faltan dependencias: descargandolas..."
    & (Join-Path $root "third_party\get_deps.ps1")
}

# 4. LibRaw (RAW photos) as a DLL of its own, loaded with the first RAW. Compiled only once. /openmp: develops with every
#    core, and for that it needs vcomp140.dll, which comes with Visual Studio to be distributed with the programs
$rawOut = Join-Path $root "third_party\libraw\build"
if (-not (Test-Path (Join-Path $rawOut "libraw.dll")) -or -not (Test-Path (Join-Path $rawOut "vcomp140.dll"))) {
    Write-Host "Compilando LibRaw (solo la primera vez)..."
    New-Item -ItemType Directory -Path $rawOut -Force | Out-Null
    # Everything except the _ph files, which stand for the parts that somebody may want to leave out
    Get-ChildItem (Join-Path $rawSrc "src") -Recurse -Filter "*.cpp" | Where-Object { $_.Name -notlike "*_ph.cpp" } |
        ForEach-Object { $_.FullName.Substring($rawSrc.Length + 1) } | Set-Content (Join-Path $rawOut "sources.txt") -Encoding ASCII
    $cmd = "`"$vcvars`" && cd /d `"$rawSrc`" && cl.exe /nologo /LD /MP /O2 /MT /EHsc /W0 /openmp /DNDEBUG /DWIN32 /DLIBRAW_BUILDLIB /I. /Fo:`"$rawOut\\`" /Fe:`"$rawOut\libraw.dll`" @`"$rawOut\sources.txt`" /link ws2_32.lib && for /d %D in (`"!VCToolsRedistDir!x64\Microsoft.VC*.OpenMP`") do copy /y `"%D\vcomp140.dll`" `"$rawOut\`""
    cmd.exe /v:on /c $cmd
    Remove-Item (Join-Path $rawOut "*.obj") -ErrorAction SilentlyContinue
    if (-not (Test-Path (Join-Path $rawOut "libraw.dll"))) { throw "No se pudo compilar LibRaw" }
    if (-not (Test-Path (Join-Path $rawOut "vcomp140.dll"))) { throw "Falta vcomp140.dll en la carpeta VC\Redist de Visual Studio" }
}

# 5. Compile resource (/c65001 UTF-8, icon + manifest) + C++20 release binary (/utf-8, static CRT /MT, zero external DLLs)
#    /MANIFEST:NO: the manifest comes from res\pachiri.manifest (embedded through pachiri.rc)
$cmd = "`"$vcvars`" && cd /d `"$root`" && rc.exe /nologo /c65001 /i `"src`" /fo `"$buildDir\pachiri.res`" `"res\pachiri.rc`" && cl.exe /nologo /utf-8 /std:c++20 /O2 /GL /EHsc /MT /W3 /DNDEBUG $define /I`"third_party\mpv\include`" /I`"third_party\libraw\LibRaw-0.22.3`" /Fo:`"$buildDir\\`" /Fe:`"$buildDir\Pachiri.exe`" `"src\main.cpp`" `"$buildDir\pachiri.res`" /link /LTCG /SUBSYSTEM:WINDOWS /OPT:REF /OPT:ICF /MANIFEST:NO"
cmd.exe /c $cmd
if ($LASTEXITCODE -ne 0) {
    throw "Error de compilacion (exit code $LASTEXITCODE)"
}

# 6. Ship the dependencies next to the exe (only copied when they changed: libmpv is big)
function Copy-IfChanged($src, $dst) {
    $s = Get-Item $src
    $same = (Test-Path $dst) -and ((Get-Item $dst).Length -eq $s.Length) -and ((Get-Item $dst).LastWriteTimeUtc -eq $s.LastWriteTimeUtc)
    if (-not $same) {
        New-Item -ItemType Directory -Path (Split-Path -Parent $dst) -Force | Out-Null
        Copy-Item -Path $s.FullName -Destination $dst -Force
    }
}
Copy-IfChanged (Join-Path $mpvDir "libmpv-2.dll") (Join-Path $buildDir "libmpv-2.dll")
Copy-IfChanged (Join-Path $vkDir "vulkan-1.dll") (Join-Path $buildDir "vulkan\vulkan-1.dll")
Copy-IfChanged (Join-Path $vkDir "VulkanRT-License.txt") (Join-Path $buildDir "vulkan\VulkanRT-License.txt")
Copy-IfChanged (Join-Path $rawOut "libraw.dll") (Join-Path $buildDir "raw\libraw.dll")
Copy-IfChanged (Join-Path $rawOut "vcomp140.dll") (Join-Path $buildDir "raw\vcomp140.dll")
Get-Content (Join-Path $rawSrc "COPYRIGHT"), (Join-Path $rawSrc "LICENSE.LGPL") | Set-Content (Join-Path $buildDir "raw\LibRaw-License.txt") -Encoding ASCII

$exe = Get-Item (Join-Path $buildDir "Pachiri.exe")
Write-Host ("Compilado con exito: {0} ({1:N1} KB)" -f $exe.FullName, ($exe.Length / 1KB))
