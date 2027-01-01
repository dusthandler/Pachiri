$ErrorActionPreference = "Stop"
$ProgressPreference = "SilentlyContinue"   # Invoke-WebRequest is much faster without the progress bar
# Downloads what Pachiri needs besides its own code, always the same versions, checked by SHA-256:
#   third_party\engine\  libmpv-2.dll (video and audio) and heif\libheif.dll (HEIC and AVIF photos), with their headers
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
    # ---- 1. The engine: libmpv (video and audio) and libheif (HEIC and AVIF photos), with their headers and licenses.
    #         Built with build-engine-windows.sh of this same folder
    $engineDir = Join-Path $here "engine"
    $mpvSha = "270AD0AFAB5E919962DE3FFB65864D51C01C1534330F8C4A2D12647A7514A792"
    $heifSha = "EE483F57DC47B40A09D618B9D5A30FEF9677BE9515021F2C4CD8F861EAC29EEA"
    if ((Test-Hash (Join-Path $engineDir "libmpv-2.dll") $mpvSha) -and (Test-Hash (Join-Path $engineDir "heif\libheif.dll") $heifSha)) {
        Write-Host "El motor ya esta en $engineDir"
    } else {
        $zip = Get-Download "https://github.com/dusthandler/Pachiri/releases/download/motor-1/Pachiri-motor-1-windows-x64.zip" `
                            "63AE741434C61D8F66FC61BAF53AFAE0EB0DE1C9CC6EC819E5E98017237D00E1" $tmp "Pachiri-motor-1-windows-x64.zip"
        if (Test-Path $engineDir) { Remove-Item $engineDir -Recurse -Force }
        Expand-Archive -Path $zip -DestinationPath $engineDir -Force
        Write-Host "Motor listo en $engineDir"
    }

    # ---- 2. LibRaw 0.22.3 (camera RAW files), official source code ----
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
