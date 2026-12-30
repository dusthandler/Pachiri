$ErrorActionPreference = "Stop"
$ProgressPreference = "SilentlyContinue"   # Invoke-WebRequest is much faster without the progress bar
# Downloads what Pachiri needs besides its own code, always the same versions, checked by SHA-256:
#   third_party\mpv\     libmpv-2.dll + headers: the video engine
#   third_party\vulkan\  vulkan-1.dll: Vulkan loader, used only on PCs whose graphics driver did not install one
#   third_party\libraw\  source code of LibRaw, for the RAW photos: build.ps1 compiles it

$here = Split-Path -Parent $MyInvocation.MyCommand.Path

function Get-Download($url, $sha, $tmp, $name) {
    $file = Join-Path $tmp $name
    Write-Host "Descargando $name..."
    [Net.ServicePointManager]::SecurityProtocol = [Net.ServicePointManager]::SecurityProtocol -bor [Net.SecurityProtocolType]::Tls12
    Invoke-WebRequest -Uri $url -OutFile $file -UseBasicParsing
    if ((Get-FileHash $file -Algorithm SHA256).Hash -ne $sha) {
        throw "$name no coincide con la huella esperada. No se ha instalado nada."
    }
    return $file
}

function Test-Hash($file, $sha) {
    return (Test-Path $file) -and ((Get-FileHash $file -Algorithm SHA256).Hash -eq $sha)
}

$tmp = Join-Path $env:TEMP ("pachiri_deps_" + [guid]::NewGuid().ToString("N"))
New-Item -ItemType Directory -Path $tmp -Force | Out-Null
try {
    # ---- 1. Video engine: libmpv (shinchiro/mpv-winbuild-cmake, release 20261210) ----
    $mpvDir = Join-Path $here "mpv"
    $mpvDllSha = "0CDEA144D82472C0FA7B74E6184D30CBEA123D2BCAD9F4F8DEC9BDED4FCCB62A"
    if ((Test-Hash (Join-Path $mpvDir "libmpv-2.dll") $mpvDllSha) -and (Test-Path (Join-Path $mpvDir "include\mpv\client.h"))) {
        Write-Host "El motor de video ya esta en $mpvDir"
    } else {
        $archive = Get-Download "https://github.com/shinchiro/mpv-winbuild-cmake/releases/download/20261210/mpv-dev-x86_64-20261210-git-afd386480c.7z" `
                                "9F7CB0C52E4E1297AA5AB2E33FE59273B81646A8D93B9361042D8D4C875D3AF5" $tmp "mpv-dev.7z"
        # .7z: 7-Zip if installed; otherwise the tar.exe that comes with Windows (reads .7z on recent versions)
        $out = Join-Path $tmp "mpv"
        New-Item -ItemType Directory -Path $out -Force | Out-Null
        $sevenZip = @("$env:ProgramFiles\7-Zip\7z.exe", "${env:ProgramFiles(x86)}\7-Zip\7z.exe") |
            Where-Object { $_ -and (Test-Path $_) } | Select-Object -First 1
        if ($sevenZip) {
            & $sevenZip x -y "-o$out" $archive | Out-Null
        } else {
            $prev = $ErrorActionPreference
            $ErrorActionPreference = "Continue"   # a failed tar is reported below, with a clearer message
            & tar.exe -xf $archive -C $out 2>$null
            $ErrorActionPreference = $prev
        }
        $newDll = Join-Path $out "libmpv-2.dll"
        if (-not (Test-Path $newDll) -or -not (Test-Path (Join-Path $out "include\mpv\client.h"))) {
            throw "No se pudo descomprimir el .7z. Instala 7-Zip (https://www.7-zip.org) y vuelve a ejecutar este script."
        }
        if (-not (Test-Hash $newDll $mpvDllSha)) { throw "libmpv-2.dll no coincide con la huella esperada. No se ha instalado nada." }
        New-Item -ItemType Directory -Path (Join-Path $mpvDir "include\mpv") -Force | Out-Null
        Copy-Item -Path $newDll -Destination (Join-Path $mpvDir "libmpv-2.dll") -Force
        Copy-Item -Path (Join-Path $out "include\mpv\*.h") -Destination (Join-Path $mpvDir "include\mpv") -Force
        Write-Host "Motor de video listo en $mpvDir"
    }

    # ---- 2. Vulkan loader (LunarG Vulkan Runtime 1.4.357.0, official redistributable components) ----
    $vkDir = Join-Path $here "vulkan"
    $vkDllSha = "CD862090370454630B31B174E3D4EB474FDA38EA034998D1FE1767B0C99A8696"
    if (Test-Hash (Join-Path $vkDir "vulkan-1.dll") $vkDllSha) {
        Write-Host "Vulkan ya esta en $vkDir"
    } else {
        $zip = Get-Download "https://sdk.lunarg.com/sdk/download/1.4.357.0/windows/VulkanRT-X64-1.4.357.0-Components.zip" `
                            "A14672EFED15AAFC7F5A16572D35CD3A3416EADF670AEEE3CDF50EE32D5FBF83" $tmp "VulkanRT-Components.zip"
        $out = Join-Path $tmp "vk"
        Expand-Archive -Path $zip -DestinationPath $out -Force
        $src = Join-Path $out "VulkanRT-X64-1.4.357.0-Components"
        if (-not (Test-Hash (Join-Path $src "x64\vulkan-1.dll") $vkDllSha)) { throw "vulkan-1.dll no coincide con la huella esperada." }
        New-Item -ItemType Directory -Path $vkDir -Force | Out-Null
        Copy-Item -Path (Join-Path $src "x64\vulkan-1.dll") -Destination $vkDir -Force
        Copy-Item -Path (Join-Path $src "VulkanRT-License.txt") -Destination $vkDir -Force
        Write-Host "Vulkan listo en $vkDir"
    }

    # ---- 3. LibRaw 0.22.3 (camera RAW files), official source code ----
    $rawDir = Join-Path $here "libraw"
    if (Test-Path (Join-Path $rawDir "LibRaw-0.22.3\libraw\libraw.h")) {
        Write-Host "LibRaw ya esta en $rawDir"
    } else {
        $zip = Get-Download "https://github.com/LibRaw/LibRaw/archive/refs/tags/0.22.3.zip" `
                            "EA2F0DF6FF1CE7FD4D9A21780385A8BA4B195C95173FCEBE7E543D5AD7C0DB5E" $tmp "LibRaw-0.22.3.zip"
        New-Item -ItemType Directory -Path $rawDir -Force | Out-Null
        Expand-Archive -Path $zip -DestinationPath $rawDir -Force
        Write-Host "LibRaw listo en $rawDir"
    }
} finally {
    Remove-Item -Path $tmp -Recurse -Force -ErrorAction SilentlyContinue
}
