#!/bin/sh
# Añade Pachiri al menú de aplicaciones (solo para tu usuario, no necesita contraseña).
# Con --predeterminado, además lo pone como visor predeterminado de fotos y vídeos.
cd "$(dirname "$(readlink -f "$0")")" || exit 1
if [ "$1" = "--predeterminado" ]; then
    ./pachiri --predeterminado
else
    ./pachiri --instalar
    echo "Si quieres que las fotos y vídeos se abran con Pachiri al hacer doble clic: ./instalar.sh --predeterminado"
fi
