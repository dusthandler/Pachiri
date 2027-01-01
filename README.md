<p align="center">
  <img src="docs/pachi.svg" width="128" alt="Pachi, la mascota de Pachiri, guiñando un ojo">
</p>

<h1 align="center">Pachiri</h1>

<p align="center">Visor de fotos y vídeos ligero y rápido. Abre tus fotos y vídeos en un parpadeo, y también audios sueltos.</p>

Pachiri (ぱちり) es, en japonés, el sonido de un parpadeo o del clic de una cámara. Funciona en **Windows** y
**Linux**.

Pachiri está escrito en C++ sin frameworks: en Windows directamente sobre Win32, Direct2D y WIC; en Linux sobre
SDL3 y OpenGL, con la misma interfaz y los mismos atajos. Abre una foto al instante, pasa a la siguiente sin
esperas y no deja nada corriendo en segundo plano. Cuando abres un vídeo o un audio, carga el motor de
[mpv](https://mpv.io) (el mismo que usan muchos reproductores) y, al volver a una foto, lo cierra del todo: las
fotos van igual de rápidas que si el vídeo no existiera.

## Qué hace

**Fotos**
- JPEG, PNG, WebP, GIF animado, BMP, TIFF (varias páginas), ICO, HEIC/HEIF y AVIF. En Linux vienen todos incluidos. En
  Windows, HEIC y AVIF los abre el propio Windows con sus extensiones de la Microsoft Store: la de HEIF y la de AV1 son
  gratis, y la de HEVC, que es la que piden las fotos de los iPhone, cuesta alrededor de 1 €. Si te falta alguna, Pachiri
  te dice cuál es y te lleva a ella.
- **RAW** de Canon, Nikon, Sony, Fujifilm, Panasonic, Olympus, Pentax, Leica, Samsung, DJI, móviles (DNG)… Se abren
  tan rápido como un JPG, porque primero enseña el que la cámara guarda dentro, y se revelan cuando te acercas y a ese
  JPG le faltan píxeles. El archivo RAW nunca se toca: lo que giras o recortas se guarda aparte, en un JPG.
- Si tu cámara guarda RAW y JPG de cada foto, salen los dos para que puedas compararlos, y un botón los junta para que
  cada foto salga una sola vez.
- Respeta la orientación EXIF y los colores de cada foto, también los que no son los normales de una pantalla (sRGB): el
  Display P3 de los iPhone y de muchos Android, el Adobe RGB de las cámaras…
- Zoom suave, 1:1 real, pantalla completa, tira de miniaturas y panel de información (tamaño, cámara, EXIF…).
- Girar, voltear y recortar. Los giros de JPEG se guardan **sin pérdida** cuando es posible.
- Imprimir, con la ventana de Windows para imprimir fotos o con la de tu escritorio en Linux.
- Copiar al portapapeles y enviar a la Papelera.
- Las fotos que están en la nube (OneDrive, iCloud…) o en el móvil y no en el PC también se abren: mientras llegan, la
  ventana no se queda parada y dice por dónde van.

**Vídeos**
- Prácticamente cualquier formato: MP4, MKV, WebM, MOV, AVI, WMV, TS, MPG… con H.264, HEVC, VP9, AV1 y demás.
- Decodificación por la tarjeta gráfica cuando es fiable.
- Varias pistas de audio y subtítulos (los del idioma del sistema se eligen solos; también carga `.srt` externos).
- Zoom y desplazamiento como en las fotos, velocidad de reproducción, fotograma a fotograma y volumen que se
  recuerda.
- Fotos y vídeos de una misma carpeta se recorren seguidos, con la tira de miniaturas también en los vídeos.

**Audios**
- MP3, M4A, FLAC, WAV, OGG, Opus (como las notas de voz de WhatsApp), WMA, AIFF… con la carátula, el título y el artista
  si los llevan.
- Van aparte de las fotos: desde un audio se pasa al siguiente audio de la carpeta, y desde una foto, a la siguiente foto.

## Atajos

| Fotos | | Vídeos y audios | |
|---|---|---|---|
| ← → | Anterior / siguiente | Espacio | Reproducir / pausa |
| Re Pág / Av Pág | Anterior / siguiente | ← → | −5 s / +5 s (Ctrl: 30 s, Mayús: 1 s) |
| Inicio / Fin | Primera / última | ↑ ↓ | Volumen |
| R / L / H | Girar / voltear | M | Silenciar |
| C | Recortar | S / A | Cambiar subtítulos / audio |
| Ctrl+C | Copiar imagen | , . | Fotograma anterior / siguiente |
| Ctrl+S | Guardar cambios | Mayús + , . | Más lenta / más rápida |
| T / I | Fondo / información | Re Pág / Av Pág | Archivo anterior / siguiente |
| J | Juntar / separar RAW y JPG | Clic / doble clic | Pausa / pantalla completa |
| Ctrl+P | Imprimir | Clic derecho | Menú |
| Clic | Mostrar / ocultar barra | | |

En los dos modos: **rueda** o **+ −** zoom (en vídeos, la rueda sobre la barra cambia el volumen),
**arrastrar** para moverte con zoom, **0** ajustar a la ventana, **1** tamaño real, **B** miniaturas,
**F** pantalla completa, **Supr** a la Papelera, **Ctrl+O** abrir, **Ctrl+E** mostrar en la carpeta y
**Esc** salir.

## Instalar

### Windows

1. Descarga `Pachiri-…-windows-x64.zip` y descomprímelo entero.
2. Abre `Pachiri.exe` y pulsa **Instalar Pachiri**. Se copia a `%LOCALAPPDATA%\Pachiri`, se añade al menú Inicio
   y a «Abrir con», y ya puedes borrar la carpeta que descargaste. Es solo para tu usuario y no pide permisos de
   administrador.
3. Para que tus fotos y vídeos se abran siempre con él: *Configuración → Aplicaciones → Aplicaciones
   predeterminadas → Pachiri*.

Pachiri no está firmado, así que Windows puede avisar la primera vez de que no lo conoce («Windows protegió su
PC»): *Más información → Ejecutar de todas formas*.

También funciona sin instalar, abriendo `Pachiri.exe` desde su carpeta. Para actualizarlo, descarga la versión nueva
y repite los pasos: conserva tus ajustes. Para quitarlo: *Configuración → Aplicaciones → Aplicaciones instaladas →
Pachiri → Desinstalar*.

Sin ventanas: `Pachiri.exe --instalar --silencioso` y `Pachiri.exe --desinstalar --silencioso` (devuelven 0 si ha
ido bien, 1 si ha fallado y 2 si Pachiri estaba abierto).

### Linux

1. Descarga `Pachiri-…-linux-x86_64.tar.gz` y descomprímelo.
2. Abre `pachiri` (en GNOME: clic derecho → *Ejecutar como un programa*) y pulsa **Instalar Pachiri**. Se copia a
   `~/.local/share/Pachiri`, se añade al menú de aplicaciones y a «Abrir con», y ya puedes borrar la carpeta que
   descargaste. Es solo para tu usuario y no pide contraseña.
3. Con **Usarlo por defecto**, tus fotos y vídeos se abrirán siempre con él.

También funciona sin instalar, desde su carpeta. Para actualizarlo, descarga la versión nueva y repite los pasos:
conserva tus ajustes. Para quitarlo: `~/.local/share/Pachiri/pachiri --desinstalar`. Desde la terminal también valen
`./pachiri --instalar` y `./pachiri --predeterminado`.

La carpeta lleva todo lo que necesita (también el motor de vídeo), así que funciona igual en Ubuntu, Fedora,
Nobara, Mint, Debian, Arch… de 2024 en adelante (glibc 2.39 o posterior), con X11 o Wayland. Usa la gráfica
para decodificar vídeo con VA-API (Intel, AMD) y NVDEC (NVIDIA) cuando está disponible.

## Compilar

### Windows

Requisitos: Windows 10/11 x64 y *Build Tools para Visual Studio 2022* con «Desarrollo para el escritorio con C++».

```powershell
.\build.ps1                     # compila build\Pachiri.exe y deja al lado las DLL que usa
.\build\Pachiri.exe --instalar  # opcional: instala la versión compilada
.\build.ps1 -Prueba             # compila aparte «PachiriPrueba», para probar la instalación sin tocar la tuya
```

Las dependencias no están en el repositorio: la DLL del motor de vídeo pesa más de 100 MB (el límite de GitHub
por archivo). La primera vez, `build.ps1` las descarga con `third_party\get_deps.ps1`, que baja siempre las mismas
versiones y comprueba su huella SHA-256:

- **libmpv** (motor de vídeo), de [shinchiro/mpv-winbuild-cmake](https://github.com/shinchiro/mpv-winbuild-cmake).
  Si tu Windows no sabe abrir archivos `.7z`, instala [7-Zip](https://www.7-zip.org).
- **vulkan-1.dll**, el cargador oficial de Vulkan (LunarG). libmpv no arranca sin él aunque Pachiri reproduzca con
  Direct3D 11. Casi todos los PC ya lo tienen por el controlador de la gráfica; Pachiri solo usa su copia (carpeta
  `vulkan`) en los que no.
- **LibRaw** (fotos RAW), de [LibRaw/LibRaw](https://github.com/LibRaw/LibRaw). Este llega como código y `build.ps1` lo
  compila la primera vez. Pachiri solo carga su DLL (carpeta `raw`) cuando hay un RAW que abrir.

### Linux

Requisitos: CMake, Ninja, un compilador de C++20 y las bibliotecas de desarrollo de SDL3, FreeType, libpng,
libjpeg-turbo, libwebp, giflib, libtiff, libheif, libexif, lcms2, LibRaw, libmpv, FFmpeg, fontconfig y D-Bus. En Ubuntu
24.04 (SDL3 hay que compilarlo aparte si tu distribución no lo trae):

```sh
sudo apt install cmake ninja-build g++ libfreetype-dev libpng-dev libturbojpeg0-dev libwebp-dev libgif-dev \
    libtiff-dev libheif-dev libheif-plugin-libde265 libheif-plugin-dav1d libexif-dev liblcms2-dev libraw-dev \
    libmpv-dev libavformat-dev libavcodec-dev libswscale-dev libavutil-dev libfontconfig-dev libdbus-1-dev
cd linux
cmake -B build -G Ninja && cmake --build build
./build/pachiri foto.jpg
```

libmpv, FFmpeg, LibRaw, lcms2, fontconfig y D-Bus se cargan solo cuando hacen falta (el primer vídeo, el primer RAW, la
primera foto en CMYK, el primer nombre en japonés, la primera foto que imprimes), como en Windows.

`linux/packaging/build-portable.sh` prepara la carpeta portable de las descargas. Usa un FFmpeg y un libmpv
compilados solo con lo que un reproductor necesita (decodificadores, sin codificadores ni extras), con
`linux/packaging/build-deps.sh`; así la descarga pesa una fracción de lo que pesaría con los de la distribución. El
mismo script compila el último LibRaw, que conoce más cámaras que el de las distribuciones.

## Licencia

Pachiri es software libre bajo la licencia **GNU GPL versión 3 o posterior** (ver [LICENSE](LICENSE)).
Puedes usarlo, estudiarlo, modificarlo y redistribuirlo, también cobrando por ello, siempre que las versiones
que distribuyas sigan siendo GPL y con su código fuente disponible.

El motor de vídeo (libmpv con FFmpeg y otras bibliotecas) y LibRaw tienen sus propias licencias, todas compatibles: ver
[THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).
