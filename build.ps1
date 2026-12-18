$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $MyInvocation.MyCommand.Path
$buildDir = Join-Path $root "build"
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

# 3. Dependencies: video engine (libmpv, loaded only when a video is opened) and the fallback Vulkan loader
$mpvDir = Join-Path $root "third_party\mpv"
$vkDir = Join-Path $root "third_party\vulkan"
if (-not (Test-Path (Join-Path $mpvDir "include\mpv\client.h")) -or -not (Test-Path (Join-Path $mpvDir "libmpv-2.dll")) -or
    -not (Test-Path (Join-Path $vkDir "vulkan-1.dll"))) {
    Write-Host "Faltan dependencias: descargandolas..."
    & (Join-Path $root "third_party\get_deps.ps1")
}

# 4. Compile resource (/c65001 UTF-8, icon + manifest) + C++20 release binary (/utf-8, static CRT /MT, zero external DLLs)
#    /MANIFEST:NO: the manifest comes from res\pachiri.manifest (embedded through pachiri.rc)
$cmd = "`"$vcvars`" && cd /d `"$root`" && rc.exe /nologo /c65001 /fo `"$buildDir\pachiri.res`" `"res\pachiri.rc`" && cl.exe /nologo /utf-8 /std:c++20 /O2 /GL /EHsc /MT /W3 /DNDEBUG /I`"third_party\mpv\include`" /Fo:`"$buildDir\\`" /Fe:`"$buildDir\Pachiri.exe`" `"src\main.cpp`" `"$buildDir\pachiri.res`" /link /LTCG /SUBSYSTEM:WINDOWS /OPT:REF /OPT:ICF /MANIFEST:NO"
cmd.exe /c $cmd
if ($LASTEXITCODE -ne 0) {
    throw "Error de compilacion (exit code $LASTEXITCODE)"
}

# 5. Ship the dependencies next to the exe (only copied when they changed: libmpv is big)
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

$exe = Get-Item (Join-Path $buildDir "Pachiri.exe")
Write-Host ("Compilado con exito: {0} ({1:N1} KB)" -f $exe.FullName, ($exe.Length / 1KB))
