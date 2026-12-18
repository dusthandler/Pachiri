$ErrorActionPreference = "Stop"
# Instala Pachiri para el usuario actual, sin permisos de administrador:
#   - copia Pachiri.exe, el motor de vídeo y el cargador de Vulkan a %LOCALAPPDATA%\Pachiri
#   - lo registra para fotos y vídeos (Abrir con y Aplicaciones predeterminadas) y crea su acceso en el menú Inicio
# Si encuentra una instalación de Velo (el nombre anterior de Pachiri), la sustituye y conserva sus ajustes.
# Funciona tanto desde el código (exe en build\) como desde el zip de descarga (exe junto a este script).

$root = Split-Path -Parent $MyInvocation.MyCommand.Path
$srcDir = Join-Path $root "build"
if (-not (Test-Path (Join-Path $srcDir "Pachiri.exe"))) { $srcDir = $root }
$srcExe = Join-Path $srcDir "Pachiri.exe"
if (-not (Test-Path $srcExe)) {
    throw "No se encontró Pachiri.exe ni en build\ ni junto a este script. Si tienes el código, ejecuta build.ps1 primero."
}

$installDir = Join-Path $env:LOCALAPPDATA "Pachiri"
$dstExe = Join-Path $installDir "Pachiri.exe"
$oldDir = Join-Path $env:LOCALAPPDATA "Velo"

# Windows no puede sobrescribir un .exe abierto
$open = Get-Process -Name "Pachiri", "Velo" -ErrorAction SilentlyContinue |
    Where-Object { $_.Path -and ($_.Path -like "$installDir\*" -or $_.Path -like "$oldDir\*") }
if ($open) {
    throw "Pachiri está abierto. Ciérralo y vuelve a ejecutar este script."
}

$imageExts = @(".jpg",".jpeg",".jfif",".png",".webp",".gif",".bmp",".dib",".tif",".tiff",".ico",".heic",".heif",".avif")
$videoExts = @(".mp4",".m4v",".mov",".mkv",".webm",".avi",".wmv",".asf",".flv",".f4v",".mpg",".mpeg",".m2v",".ts",".m2ts",".mts",".3gp",".3g2",".ogv",".vob",".divx")

# Quita del registro todo lo de una app ("Velo" o "Pachiri"): ProgIDs, Abrir con, Capabilities y acceso del menú Inicio
function Remove-AppRegistration($name) {
    foreach ($ext in ($imageExts + $videoExts)) {
        $key = "HKCU:\Software\Classes\$ext\OpenWithProgids"
        if (Test-Path $key) {
            Remove-ItemProperty -Path $key -Name "$name.Image" -ErrorAction SilentlyContinue
            Remove-ItemProperty -Path $key -Name "$name.Video" -ErrorAction SilentlyContinue
        }
    }
    foreach ($key in @("HKCU:\Software\Classes\$name.Image", "HKCU:\Software\Classes\$name.Video",
                       "HKCU:\Software\Classes\Applications\$name.exe", "HKCU:\Software\$name")) {
        if (Test-Path $key) { Remove-Item -Path $key -Recurse -Force }
    }
    if (Test-Path "HKCU:\Software\RegisteredApplications") {
        Remove-ItemProperty -Path "HKCU:\Software\RegisteredApplications" -Name $name -ErrorAction SilentlyContinue
    }
    $lnk = Join-Path $env:APPDATA "Microsoft\Windows\Start Menu\Programs\$name.lnk"
    if (Test-Path $lnk) { Remove-Item $lnk -Force }
}

# 1. Copiar los archivos
New-Item -ItemType Directory -Path $installDir -Force | Out-Null
Copy-Item -Path $srcExe -Destination $dstExe -Force

# Motor de vídeo (solo se carga al abrir un vídeo) y cargador de Vulkan de reserva.
# Se copian solo si cambiaron: libmpv es grande.
function Copy-IfChanged($src, $dst) {
    $s = Get-Item $src
    $same = (Test-Path $dst) -and ((Get-Item $dst).Length -eq $s.Length) -and ((Get-Item $dst).LastWriteTimeUtc -eq $s.LastWriteTimeUtc)
    if (-not $same) {
        New-Item -ItemType Directory -Path (Split-Path -Parent $dst) -Force | Out-Null
        Copy-Item -Path $s.FullName -Destination $dst -Force
    }
}
foreach ($d in @("libmpv-2.dll", "vulkan\vulkan-1.dll", "vulkan\VulkanRT-License.txt")) {
    $src = Join-Path $srcDir $d
    if (Test-Path $src) {
        Copy-IfChanged $src (Join-Path $installDir $d)
    } else {
        Write-Warning "No se encontró $d. Pachiri abrirá fotos, pero puede que no vídeos."
    }
}

# 2. Sustituir Velo, si estaba instalado, conservando sus ajustes
$veloWasDefault = $false
$hadVelo = (Test-Path $oldDir) -or (Test-Path "HKCU:\Software\Classes\Velo.Image")
if ($hadVelo) {
    $oldIni = Join-Path $oldDir "settings.ini"
    $newIni = Join-Path $installDir "settings.ini"
    if ((Test-Path $oldIni) -and -not (Test-Path $newIni)) { Copy-Item $oldIni $newIni }
    # La elección del usuario está en UserChoice (Windows 10) o en UserChoiceLatest (Windows 11 24H2 y posteriores)
    foreach ($ext in ($imageExts + $videoExts)) {
        $base = "HKCU:\Software\Microsoft\Windows\CurrentVersion\Explorer\FileExts\$ext"
        if (-not (Test-Path $base)) { continue }
        $keys = Get-ChildItem -Path $base -Recurse -ErrorAction SilentlyContinue |
            Where-Object { $_.PSPath -match '\\UserChoice[^\\]*(\\|$)' }
        foreach ($k in $keys) {
            foreach ($n in $k.GetValueNames()) {
                $v = [string]$k.GetValue($n)
                if ($v -like "Velo.*" -or $v -like "*Velo.exe*") { $veloWasDefault = $true }
            }
        }
        if ($veloWasDefault) { break }
    }
    Remove-AppRegistration "Velo"
    if (Test-Path $oldDir) { Remove-Item $oldDir -Recurse -Force }
}

# 3. Registrar Pachiri (HKCU: sin administrador; visible en Abrir con y en Aplicaciones predeterminadas)
$progIds = @{ "Pachiri.Image" = "Imagen (Pachiri)"; "Pachiri.Video" = "Vídeo (Pachiri)" }
foreach ($progId in $progIds.Keys) {
    New-Item -Path "HKCU:\Software\Classes\$progId" -Force | Out-Null
    Set-ItemProperty -Path "HKCU:\Software\Classes\$progId" -Name "(Default)" -Value $progIds[$progId]
    New-Item -Path "HKCU:\Software\Classes\$progId\DefaultIcon" -Force | Out-Null
    Set-ItemProperty -Path "HKCU:\Software\Classes\$progId\DefaultIcon" -Name "(Default)" -Value "`"$dstExe`",0"
    New-Item -Path "HKCU:\Software\Classes\$progId\shell\open\command" -Force | Out-Null
    Set-ItemProperty -Path "HKCU:\Software\Classes\$progId\shell\open\command" -Name "(Default)" -Value "`"$dstExe`" `"%1`""
}

$appKey = "HKCU:\Software\Classes\Applications\Pachiri.exe"
New-Item -Path "$appKey\shell\open\command" -Force | Out-Null
Set-ItemProperty -Path "$appKey" -Name "FriendlyAppName" -Value "Pachiri"
Set-ItemProperty -Path "$appKey\shell\open\command" -Name "(Default)" -Value "`"$dstExe`" `"%1`""
New-Item -Path "$appKey\SupportedTypes" -Force | Out-Null

$capKey = "HKCU:\Software\Pachiri\Capabilities"
New-Item -Path "$capKey\FileAssociations" -Force | Out-Null
Set-ItemProperty -Path $capKey -Name "ApplicationName" -Value "Pachiri"
Set-ItemProperty -Path $capKey -Name "ApplicationDescription" -Value "Visor de fotos y vídeos ligero y rápido."

$assoc = @()
foreach ($ext in $imageExts) { $assoc += ,@($ext, "Pachiri.Image") }
foreach ($ext in $videoExts) { $assoc += ,@($ext, "Pachiri.Video") }
foreach ($pair in $assoc) {
    $ext = $pair[0]; $progId = $pair[1]
    Set-ItemProperty -Path "$appKey\SupportedTypes" -Name $ext -Value ""
    Set-ItemProperty -Path "$capKey\FileAssociations" -Name $ext -Value $progId
    New-Item -Path "HKCU:\Software\Classes\$ext\OpenWithProgids" -Force | Out-Null
    Set-ItemProperty -Path "HKCU:\Software\Classes\$ext\OpenWithProgids" -Name $progId -Value ""
}

New-Item -Path "HKCU:\Software\RegisteredApplications" -Force | Out-Null
Set-ItemProperty -Path "HKCU:\Software\RegisteredApplications" -Name "Pachiri" -Value "Software\Pachiri\Capabilities"

# 4. Acceso en el menú Inicio
$startMenu = Join-Path $env:APPDATA "Microsoft\Windows\Start Menu\Programs\Pachiri.lnk"
$wsh = New-Object -ComObject WScript.Shell
$sc = $wsh.CreateShortcut($startMenu)
$sc.TargetPath = $dstExe
$sc.IconLocation = "$dstExe,0"
$sc.Description = "Pachiri — Visor de fotos y vídeos ligero"
$sc.Save()

# 5. Avisar al Explorador de que cambiaron las asociaciones (si no, puede necesitar reiniciarse para verlo)
if (-not ("PachiriShell.Notify" -as [type])) {
    Add-Type -Namespace PachiriShell -Name Notify -MemberDefinition '[DllImport("shell32.dll")] public static extern void SHChangeNotify(int eventId, uint flags, System.IntPtr item1, System.IntPtr item2);'
}
[PachiriShell.Notify]::SHChangeNotify(0x08000000, 0, [IntPtr]::Zero, [IntPtr]::Zero)

Write-Host "Pachiri instalado y registrado correctamente en: $dstExe"
if ($hadVelo) { Write-Host "Se ha sustituido la instalación anterior de Velo y se han conservado sus ajustes." }
if ($veloWasDefault) {
    Write-Host "Velo era tu visor predeterminado: elige Pachiri en Configuración > Aplicaciones > Aplicaciones predeterminadas > Pachiri."
} else {
    Write-Host "Para usarlo por defecto: Configuración > Aplicaciones > Aplicaciones predeterminadas > Pachiri."
}
