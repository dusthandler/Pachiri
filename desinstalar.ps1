$ErrorActionPreference = "Stop"
# Deshace todo lo que hizo instalar.ps1 (solo para el usuario actual, sin administrador).
# También limpia lo que quedara de Velo, el nombre anterior de Pachiri.

$installDir = Join-Path $env:LOCALAPPDATA "Pachiri"
$oldDir = Join-Path $env:LOCALAPPDATA "Velo"
$open = Get-Process -Name "Pachiri", "Velo" -ErrorAction SilentlyContinue |
    Where-Object { $_.Path -and ($_.Path -like "$installDir\*" -or $_.Path -like "$oldDir\*") }
if ($open) {
    throw "Pachiri está abierto. Ciérralo y vuelve a ejecutar este script."
}

$exts = @(".jpg",".jpeg",".jfif",".png",".webp",".gif",".bmp",".dib",".tif",".tiff",".ico",".heic",".heif",".avif",
          ".mp4",".m4v",".mov",".mkv",".webm",".avi",".wmv",".asf",".flv",".f4v",".mpg",".mpeg",".m2v",".ts",".m2ts",".mts",".3gp",".3g2",".ogv",".vob",".divx")

foreach ($name in @("Pachiri", "Velo")) {
    foreach ($ext in $exts) {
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

# Copia instalada y sus ajustes (settings.ini)
foreach ($dir in @($installDir, $oldDir)) {
    if (Test-Path $dir) { Remove-Item $dir -Recurse -Force }
}

if (-not ("PachiriShell.Notify" -as [type])) {
    Add-Type -Namespace PachiriShell -Name Notify -MemberDefinition '[DllImport("shell32.dll")] public static extern void SHChangeNotify(int eventId, uint flags, System.IntPtr item1, System.IntPtr item2);'
}
[PachiriShell.Notify]::SHChangeNotify(0x08000000, 0, [IntPtr]::Zero, [IntPtr]::Zero)

Write-Host "Pachiri desinstalado. Si lo tenías como visor predeterminado, Windows te preguntará con qué abrir las fotos y los vídeos."
