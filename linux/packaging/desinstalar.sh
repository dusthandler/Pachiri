#!/bin/sh
# Quita Pachiri del menú de aplicaciones y de las asociaciones de archivos. Después puedes borrar esta carpeta.
cd "$(dirname "$(readlink -f "$0")")" || exit 1
./pachiri --desinstalar
