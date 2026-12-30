# Componentes de terceros

Pachiri (el código de este repositorio) es GPL-3.0-or-later. Abajo están las bibliotecas que acompañan a cada
descarga: [Windows](#windows) y [Linux](#linux).

## Windows

Junto a `Pachiri.exe` se distribuyen, sin modificar:

- **`libmpv-2.dll`**, el motor de reproducción de vídeo. Pachiri lo carga solo cuando abres un vídeo.
- **`vulkan\vulkan-1.dll`**, el cargador de Vulkan, solo para PC que no lo tengan.
- **`raw\libraw.dll`**, que lee y revela las fotos RAW, y **`raw\vcomp140.dll`**, que reparte ese trabajo entre los
  núcleos del procesador. Pachiri las carga solo cuando hay un RAW que abrir.

### libmpv-2.dll

| | |
|---|---|
| Proyecto | mpv — https://mpv.io · https://github.com/mpv-player/mpv |
| Versión | mpv v0.42.0-269-gafd386480 (cliente API 2.7) con FFmpeg N-129782-ga08586ab6 |
| Compilación | shinchiro/mpv-winbuild-cmake, publicación `20261210` — https://github.com/shinchiro/mpv-winbuild-cmake/releases/tag/20261210 |
| Archivo de origen | `mpv-dev-x86_64-20261210-git-afd386480c.7z` (SHA-256 `9f7cb0c52e4e1297aa5ab2e33fe59273b81646a8d93b9361042d8d4c875d3af5`) |
| DLL | `libmpv-2.dll` (SHA-256 `0cdea144d82472c0fa7b74e6184d30cbea123d2bcad9f4f8dec9bded4fccb62a`) |
| Licencia del conjunto | **GPL v3 o posterior** (mpv compilado en modo GPL; FFmpeg con `--enable-gpl --enable-version3`) |

La receta de compilación (`packages/*.cmake` del repositorio anterior) indica la versión y la licencia exactas de
cada biblioteca incluida. Las principales:

| Biblioteca | Para qué | Licencia |
|---|---|---|
| mpv | Reproductor | GPL-2.0-or-later (partes LGPL) |
| FFmpeg | Demuxers y decodificadores | GPL-3.0-or-later (esta compilación) |
| libplacebo | Renderizado de vídeo en GPU | LGPL-2.1-or-later |
| libass, FreeType, HarfBuzz, FriBidi, fontconfig | Subtítulos y texto | ISC, FTL, MIT, LGPL-2.1, MIT |
| dav1d, libaom, libvpx, x264, x265, SVT-AV1 | Códecs de vídeo | BSD-2, BSD-2, BSD-3, GPL-2.0+, GPL-2.0+, BSD-3-Clause-Clear |
| Opus, Vorbis, Speex, LAME, libsoxr, Rubber Band | Audio | BSD-3, BSD-3, BSD-3, LGPL-2.0+, LGPL-2.1+, GPL-2.0+ |
| libdvdcss, libdvdread, libdvdnav, libbluray | DVD y Blu-ray | GPL-2.0-or-later, GPL-2.0+, GPL-2.0+, LGPL-2.1+ |
| shaderc, glslang, SPIRV-Cross | Compilación de shaders | Apache-2.0 y BSD-3 |
| LuaJIT, MuJS | Scripts de mpv (Pachiri no los usa) | MIT, ISC |
| zlib, libpng, libjpeg-turbo, libwebp, libjxl, lcms2, zimg | Imágenes y color | Zlib, libpng, IJG/BSD-3, BSD-3, BSD-3, MIT, WTFPL |
| libcurl, LibreSSL, libssh, libxml2 | Red y formatos (Pachiri solo abre archivos locales) | curl, OpenSSL/ISC, LGPL-2.1, MIT |

### vulkan\vulkan-1.dll

| | |
|---|---|
| Proyecto | Vulkan Loader (Khronos Group), compilado y firmado por LunarG — https://github.com/KhronosGroup/Vulkan-Loader |
| Versión | Vulkan Runtime 1.4.357.0, componentes redistribuibles (`VulkanRT-X64-1.4.357.0-Components.zip`) |
| DLL | `vulkan-1.dll` (SHA-256 `cd862090370454630b31b174e3d4eb474fda38ea034998d1fe1767b0c99a8696`) |
| Licencia | Apache-2.0 y MIT (texto completo en `vulkan\VulkanRT-License.txt`) |

Pachiri solo la carga si Windows no tiene ya un cargador de Vulkan instalado por el controlador de la gráfica.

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
- libmpv y sus bibliotecas: el código de cada componente está en su proyecto original, en las versiones que fija
  la receta de compilación indicada arriba. Si distribuyes Pachiri y alguien te pide el código fuente exacto de la
  DLL que acompaña a tu versión, debes poder dárselo (GPL v3, sección 6).

## Patentes y DVD

Algunos formatos (H.264, HEVC, AAC…) están cubiertos por patentes en ciertos países. Pachiri no incluye
codificadores propios ni cobra por los códecs; es la misma situación que VLC o mpv.
`libdvdcss` (lectura de DVD cifrados) es legal en la mayoría de países, pero su estatus en EE. UU. es discutido.
