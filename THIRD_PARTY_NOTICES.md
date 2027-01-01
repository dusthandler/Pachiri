# Componentes de terceros

Pachiri (el código de este repositorio) es GPL-3.0-or-later. Abajo están las bibliotecas que acompañan a cada
descarga: [Windows](#windows) y [Linux](#linux).

## Windows

Junto a `Pachiri.exe` se distribuyen:

- **`libmpv-2.dll`**, el motor que reproduce los vídeos y los audios. Pachiri lo carga solo cuando abres uno.
- **`heif\libheif.dll`**, que abre las fotos HEIC y AVIF cuando a Windows le falta alguna de las extensiones que pide para
  ellas.
- **`raw\libraw.dll`**, que lee y revela las fotos RAW, y **`raw\vcomp140.dll`**, que reparte ese trabajo entre los
  núcleos del procesador. Pachiri las carga solo cuando hay un RAW que abrir.

### libmpv-2.dll y heif\libheif.dll

Están construidas con `third_party/build-engine-windows.sh` de este repositorio, a partir del código oficial de cada
proyecto y sin cambios: las versiones son las que dice el propio script. No llevan codificadores de vídeo ni de audio,
ni nada para leer DVD o Blu-ray, ni usan la red. Los textos completos de todas las licencias están en
`THIRD_PARTY_LICENSES.txt`, en cada descarga.

| | |
|---|---|
| Descarga | `Pachiri-motor-1-windows-x64.zip`, en https://github.com/dusthandler/Pachiri/releases/tag/motor-1 |
| `libmpv-2.dll` | SHA-256 `270ad0afab5e919962de3ffb65864d51c01c1534330f8c4a2d12647a7514a792` |
| Licencia del conjunto | **GPL v3 o posterior** (mpv en modo GPL; FFmpeg con `--enable-gpl --enable-version3`) |
| `heif\libheif.dll` | SHA-256 `ee483f57dc47b40a09d618b9d5a30fef9677be9515021f2c4cd8f861eac29eea` |
| Licencia del conjunto | **LGPL v3 o posterior**. Puedes cambiarla por otra compilación de la misma versión |

| Biblioteca | Para qué | Licencia |
|---|---|---|
| mpv 0.42.0 | Reproductor | GPL-2.0-or-later (partes LGPL) |
| FFmpeg 9.0.3 | Formatos y decodificadores de vídeo y audio | GPL-3.0-or-later (esta compilación) |
| libplacebo 7.387.0, shaderc 2026.5 (con glslang y SPIRV-Tools), SPIRV-Cross | Dibujar el vídeo con la tarjeta gráfica | LGPL-2.1-or-later, Apache-2.0 (glslang, BSD-3 y otras), Apache-2.0 |
| libass 0.17.5, FreeType 2.14.3, HarfBuzz 15.2.0, FriBidi 1.0.16, uchardet 0.0.8 | Subtítulos | ISC, FTL, MIT, LGPL-2.1-or-later, MPL-1.1/GPL/LGPL |
| dav1d 1.6.0 | Vídeo AV1 y fotos AVIF | BSD-2 |
| libheif 1.23.7, libde265 1.1.3 | Fotos HEIC y AVIF | LGPL-3.0-or-later |
| Little CMS 2.20 | Color | MIT |
| zlib 1.4, win-iconv 0.0.10, nv-codec-headers 13.0.19.1 | Compresión, alfabetos, decodificación con NVIDIA | zlib, dominio público, MIT |
| Bibliotecas de GCC y MinGW-w64 | Base de C y C++ | GPL-3.0+ con la excepción de GCC; ZPL-2.1 y MIT |

### raw\libraw.dll

| | |
|---|---|
| Proyecto | LibRaw — https://www.libraw.org · https://github.com/LibRaw/LibRaw |
| Versión | 0.22.3 (`https://github.com/LibRaw/LibRaw/archive/refs/tags/0.22.3.zip`, SHA-256 `ea2f0df6ff1ce7fd4d9a21780385a8ba4b195c95173fcebe7e543d5ad7c0db5e`) |
| Compilación | Sin cambios, con `build.ps1` de este repositorio |
| Licencia | LGPL-2.1 o CDDL-1.0, a elegir; aquí, **LGPL-2.1** (texto completo, con los avisos de dcraw, DCB, FBDD, X3F y Adobe DNG SDK, en `raw\LibRaw-License.txt`) |

Puedes cambiarla por otra compilación de la misma versión.

### raw\vcomp140.dll

Biblioteca de OpenMP de Microsoft Visual C++ 2022, que viene con el compilador para distribuirla con los programas que
la usan (https://learn.microsoft.com/visualstudio/releases/2022/redistribution). © Microsoft Corporation.

## Linux

La carpeta portable (`Pachiri-…-linux-x86_64.tar.gz`) lleva en `lib/` las bibliotecas que Pachiri necesita, para
que funcione igual en cualquier distribución. La lista completa, con el paquete y la versión exacta de cada una,
está en `lib/PAQUETES.txt` dentro de la descarga.

| Biblioteca | Para qué | Origen | Licencia |
|---|---|---|---|
| SDL 3.4 | Ventana, teclado, ratón, diálogos | Compilada de https://github.com/libsdl-org/SDL (`release-3.4.22`) | Zlib |
| FFmpeg 7.1.1 | Demuxers y decodificadores de vídeo y audio | Compilada de https://github.com/FFmpeg/FFmpeg (`n7.1.1`) con `linux/packaging/build-deps.sh`: solo decodificadores, sin codificadores ni red | GPL-3.0-or-later (esta compilación) |
| libmpv 0.40.0 | Reproductor | Compilada de https://github.com/mpv-player/mpv (`v0.40.0`) con el mismo script | GPL-2.0-or-later (compilada en modo GPL) |
| lcms2 (Little CMS) | Colores de las fotos en CMYK o con perfiles poco habituales; también la usa libplacebo | Paquete de Ubuntu 24.04 | MIT |
| libplacebo, libass, dav1d, libva, uchardet, libpulse, libvulkan… | Renderizado, subtítulos, AV1, decodificación por GPU, sonido | Paquetes de Ubuntu 24.04 | LGPL-2.1+, ISC, BSD-2, MIT, MPL-1.1/GPL/LGPL, LGPL-2.1+, Apache-2.0 |
| libjpeg-turbo, libpng, libwebp, giflib, libtiff, libheif, libde265, libexif | Fotos | Paquetes de Ubuntu 24.04 | IJG/BSD-3, libpng, BSD-3, MIT, libtiff, LGPL-3.0+, LGPL-3.0+, LGPL-2.1+ |
| LibRaw 0.22.3 | Fotos RAW | Compilada de https://github.com/LibRaw/LibRaw (`0.22.3`) con el mismo script | LGPL-2.1 o CDDL-1.0; aquí, LGPL-2.1 (`lib/LibRaw-LICENSE.txt`) |
| libgomp | Reparte el revelado de los RAW entre los núcleos | Paquete de Ubuntu 24.04 (GCC) | GPL-3.0+ con la excepción de GCC |
| Inter 4.1 (carpeta `fonts`) | Tipografía de la interfaz | https://github.com/rsms/inter | SIL Open Font License 1.1 (`fonts/OFL.txt`) |

No se incluyen las del propio sistema (glibc, controladores de la gráfica, libdrm, X11/Wayland, ALSA, fuentes):
Pachiri usa las de cada ordenador. También usa su libva si la tiene, porque va emparejada con el controlador de la
gráfica; la incluida (`lib/va`) es solo para los que no.

## Código fuente

- Pachiri: este repositorio.
- LibRaw: en Windows, `third_party\get_deps.ps1` descarga el código exacto que se compila, de su repositorio oficial.
- Linux: SDL, FFmpeg, libmpv y LibRaw se compilan con `linux/packaging/build-deps.sh`, que descarga siempre las mismas
  versiones de sus repositorios oficiales. El resto sale de paquetes de Ubuntu 24.04: su código fuente exacto se
  obtiene con `apt-get source <paquete>=<versión>` usando los datos de `lib/PAQUETES.txt`.
- Windows: `third_party/build-engine-windows.sh` descarga el código exacto de `libmpv-2.dll` y `heif\libheif.dll`, de los
  repositorios oficiales de cada proyecto, y las construye.

## Patentes

Algunos formatos (H.264, HEVC, AAC…) están cubiertos por patentes en ciertos países. Pachiri solo los reproduce, no
incluye codificadores ni cobra por nada; es la misma situación que VLC o mpv.
