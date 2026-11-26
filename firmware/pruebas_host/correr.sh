#!/usr/bin/env bash
# Compila y corre la prueba en PC de la cola en flash (no necesita el ESP32).
set -euo pipefail
cd "$(dirname "$0")"
g++ -std=c++17 -Wall -Wextra -Wno-unused-parameter -Wno-unused-result -O1 -fsanitize=address,undefined -o /tmp/prueba_cola prueba_cola.cpp
/tmp/prueba_cola
