#!/usr/bin/env bash
# Compila y corre las pruebas en PC (no necesitan el ESP32):
#   1) cola en flash (cola_flash.h)
#   2) entrega automatica de la llave (emparejado.h); necesita las cabeceras de mbedtls (apt install libmbedtls-dev)
#   3) pausa de peticiones sin Internet (pausa_red.h)
set -euo pipefail
cd "$(dirname "$0")"
FLAGS="-std=c++17 -Wall -Wextra -Wno-unused-parameter -Wno-unused-result -O1 -fsanitize=address,undefined"

echo "== emparejado.h debe ser identico en el nodo y en el concentrador =="
cmp ../nodo_c3/emparejado.h ../nodo_sensor/emparejado.h && echo "iguales"

echo "== cola en flash =="
g++ $FLAGS -o /tmp/prueba_cola prueba_cola.cpp
/tmp/prueba_cola

echo "== pausa sin Internet =="
g++ $FLAGS -o /tmp/prueba_pausa prueba_pausa.cpp
/tmp/prueba_pausa

echo "== entrega de llave =="
if [ -e /usr/include/mbedtls/ecdh.h ] || [ -e /usr/local/include/mbedtls/ecdh.h ]; then
  g++ $FLAGS -o /tmp/prueba_emparejado prueba_emparejado.cpp -lmbedcrypto
  /tmp/prueba_emparejado
else
  echo "(se omite: faltan las cabeceras de mbedtls; instala libmbedtls-dev)"
fi
