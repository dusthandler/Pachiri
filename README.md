<p align="center">
  <img src="docs/pachi.svg" width="128" alt="Pachi, la mascota de Pachiri, guiñando un ojo">
</p>

<h1 align="center">Pachiri</h1>

<p align="center">Visor de fotos y vídeos ligero y rápido. Abre tus fotos y vídeos en un parpadeo.</p>

Pachiri (ぱちり) es, en japonés, el sonido de un parpadeo o del clic de una cámara. Funciona en **Windows** y
**Linux**.

Pachiri está escrito en C++ sin frameworks: en Windows directamente sobre Win32, Direct2D y WIC; en Linux sobre
SDL3 y OpenGL, con la misma interfaz y los mismos atajos. Abre una foto al instante, pasa a la siguiente sin
esperas y no deja nada corriendo en segundo plano. Cuando abres un vídeo, carga el motor de
[mpv](https://mpv.io) (el mismo que usan muchos reproductores) y, al volver a una foto, lo cierra del todo: las
fotos van igual de rápidas que si el vídeo no existiera.

## Qué hace

**Fotos**
- JPEG, PNG, WebP, GIF animado, BMP, TIFF (varias páginas), ICO, HEIC/HEIF y AVIF (en Windows, estos dos con
  las extensiones gratuitas de la Microsoft Store; en Linux vienen incluidos).
- Respeta la orientación EXIF y el perfil de color de la foto.
- Zoom suave, 1:1 real, pantalla completa, tira de miniaturas y panel de información (tamaño, cámara, EXIF…).
- Girar, voltear y recortar. Los giros de JPEG se guardan **sin pérdida** cuando es posible.
- Copiar al portapapeles y enviar a la Papelera.

**Vídeos**
- Prácticamente cualquier formato: MP4, MKV, WebM, MOV, AVI, WMV, TS, MPG… con H.264, HEVC, VP9, AV1 y demás.
- Decodificación por la tarjeta gráfica cuando es fiable.
- Varias pistas de audio y subtítulos (los del idioma del sistema se eligen solos; también carga `.srt` externos).
- Zoom y desplazamiento como en las fotos, velocidad de reproducción, fotograma a fotograma y volumen que se
  recuerda.
- Fotos y vídeos de una misma carpeta se recorren seguidos, con la tira de miniaturas también en los vídeos.

## Atajos

| Fotos | | Vídeos | |
|---|---|---|---|
| ← → | Anterior / siguiente | Espacio | Reproducir / pausa |
| Re Pág / Av Pág | Anterior / siguiente | ← → | −5 s / +5 s (Ctrl: 30 s, Mayús: 1 s) |
| Inicio / Fin | Primera / última | ↑ ↓ | Volumen |
| R / L / H | Girar / voltear | M | Silenciar |
| C | Recortar | S / A | Cambiar subtítulos / audio |
| Ctrl+C | Copiar imagen | , . | Fotograma anterior / siguiente |
| Ctrl+S | Guardar cambios | Mayús + , . | Más lenta / más rápida |
| T / I | Fondo / información | Re Pág / Av Pág | Archivo anterior / siguiente |
| Clic | Mostrar / ocultar barra | Clic / doble clic | Pausa / pantalla completa |
| | | Clic derecho | Menú |

En los dos modos: **rueda** o **+ −** zoom (en vídeos, la rueda sobre la barra cambia el volumen),
**arrastrar** para moverte con zoom, **0** ajustar a la ventana, **1** tamaño real, **B** miniaturas,
**F** pantalla completa, **Supr** a la Papelera, **Ctrl+O** abrir, **Ctrl+E** mostrar en la carpeta y
**Esc** salir.

## Instalar

### Windows

1. Descarga `Pachiri-…-windows-x64.zip` (lleva `Pachiri.exe`, `libmpv-2.dll`, la carpeta `vulkan` e `instalar.ps1`) y descomprímelo.
2. Ejecuta `instalar.ps1` (clic derecho → *Ejecutar con PowerShell*). Copia Pachiri a
   `%LOCALAPPDATA%\Pachiri`, lo añade al menú Inicio y lo registra para fotos y vídeos. No necesita permisos de
   administrador.
3. Para usarlo por defecto: *Configuración → Aplicaciones → Aplicaciones predeterminadas → Pachiri*.

`desinstalar.ps1` lo deshace todo.

### Linux

1. Descarga `Pachiri-…-linux-x86_64.tar.gz` y descomprímelo donde quieras (por ejemplo en `~/Aplicaciones`).
2. Ya puedes abrir `pachiri`. Para tenerlo en el menú de aplicaciones, ejecuta `./instalar.sh` dentro de la
   carpeta; con `./instalar.sh --predeterminado` las fotos y vídeos se abrirán con Pachiri al hacer doble clic.
   Es solo para tu usuario y no pide contraseña. `./desinstalar.sh` lo quita.

La carpeta lleva todo lo que necesita (también el motor de vídeo), así que funciona igual en Ubuntu, Fedora,
Nobara, Mint, Debian, Arch… de 2024 en adelante (glibc 2.39 o posterior), con X11 o Wayland. Usa la gráfica
para decodificar vídeo con VA-API (Intel, AMD) y NVDEC (NVIDIA) cuando está disponible.

## Compilar

### Windows

Requisitos: Windows 10/11 x64 y *Build Tools para Visual Studio 2022* con «Desarrollo para el escritorio con C++».

```powershell
.\build.ps1                 # compila build\Pachiri.exe y deja libmpv-2.dll al lado
.\instalar.ps1             # opcional: instala y registra la versión compilada
```

Las dependencias no están en el repositorio: la DLL del motor de vídeo pesa más de 100 MB (el límite de GitHub
por archivo). La primera vez, `build.ps1` las descarga con `third_party\get_deps.ps1`, que baja siempre las mismas
versiones y comprueba su huella SHA-256:

- **libmpv** (motor de vídeo), de [shinchiro/mpv-winbuild-cmake](https://github.com/shinchiro/mpv-winbuild-cmake).
  Si tu Windows no sabe abrir archivos `.7z`, instala [7-Zip](https://www.7-zip.org).
- **vulkan-1.dll**, el cargador oficial de Vulkan (LunarG). libmpv no arranca sin él aunque Pachiri reproduzca con
  Direct3D 11. Casi todos los PC ya lo tienen por el controlador de la gráfica; Pachiri solo usa su copia (carpeta
  `vulkan`) en los que no.

### Linux

Requisitos: CMake, Ninja, un compilador de C++20 y las bibliotecas de desarrollo de SDL3, FreeType, libpng,
libjpeg-turbo, libwebp, giflib, libtiff, libheif, libexif, libmpv y FFmpeg. En Ubuntu 24.04 (SDL3 hay que
compilarlo aparte si tu distribución no lo trae):

```sh
sudo apt install cmake ninja-build g++ libfreetype-dev libpng-dev libturbojpeg0-dev libwebp-dev libgif-dev \
    libtiff-dev libheif-dev libheif-plugin-libde265 libheif-plugin-dav1d libexif-dev libmpv-dev \
    libavformat-dev libavcodec-dev libswscale-dev libavutil-dev
cd linux
cmake -B build -G Ninja && cmake --build build
./build/pachiri foto.jpg
```

libmpv y FFmpeg se cargan solo cuando hacen falta (el primer vídeo o su miniatura), como en Windows.

`linux/packaging/build-portable.sh` prepara la carpeta portable de las descargas. Usa un FFmpeg y un libmpv
compilados solo con lo que un reproductor necesita (decodificadores, sin codificadores ni extras), con
`linux/packaging/build-deps.sh`; así la descarga pesa una fracción de lo que pesaría con los de la distribución.

## Licencia

Pachiri es software libre bajo la licencia **GNU GPL versión 3 o posterior** (ver [LICENSE](LICENSE)).
Puedes usarlo, estudiarlo, modificarlo y redistribuirlo, también cobrando por ello, siempre que las versiones
que distribuyas sigan siendo GPL y con su código fuente disponible.

El motor de vídeo (libmpv con FFmpeg y otras bibliotecas) tiene sus propias licencias, todas compatibles: ver
[THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).
