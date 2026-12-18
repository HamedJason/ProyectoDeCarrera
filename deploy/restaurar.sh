#!/usr/bin/env bash
# Restauracion de la base de datos de Sentinel Home desde un respaldo de respaldo.sh.
#
# Dos usos:
#   ./restaurar.sh --probar [archivo.dump]
#       SIMULACRO: restaura en una base temporal, hace consultas de cordura y la borra. No toca la base real.
#       Hay que hacerlo de vez en cuando: un respaldo que nunca se restauro no es un respaldo probado.
#   ./restaurar.sh --en-produccion [archivo.dump]
#       Restaura sobre la base real. Antes: pide confirmacion, hace un respaldo de seguridad del estado actual
#       y detiene el backend. Despues: vuelve a levantarlo y comprueba /salud.
#
# Sin archivo se usa el respaldo diario mas reciente. Siempre se comprueba su SHA-256 antes de usarlo.
# Variables: las mismas de respaldo.sh (RESPALDO_DIR, RESPALDO_MODO, CONTENEDOR_DB), mas
#   CONFIRMAR=RESTAURAR   evita la pregunta interactiva (para scripts)
#   BACKEND_URL           direccion para comprobar /salud (por omision http://127.0.0.1:${BACKEND_PORT:-8080})
set -euo pipefail
cd "$(dirname "$0")"

ACCION="${1:-}"; ARCHIVO="${2:-}"
DESTINO="${RESPALDO_DIR:-./respaldos}"
MODO="${RESPALDO_MODO:-docker}"
CONTENEDOR_DB="${CONTENEDOR_DB:-alarma_db}"
BACKEND_URL="${BACKEND_URL:-http://127.0.0.1:${BACKEND_PORT:-8080}}"

[ "$ACCION" = "--probar" ] || [ "$ACCION" = "--en-produccion" ] || { sed -n '2,15p' "$0"; exit 2; }

if [ "$MODO" = "docker" ]; then
  PGU=$(docker exec "$CONTENEDOR_DB" printenv POSTGRES_USER)
  BD=$(docker exec "$CONTENEDOR_DB" printenv POSTGRES_DB)
  ejecutar() { docker exec -i "$CONTENEDOR_DB" "$@"; }
  CX=(-U "$PGU")
else
  BD="${PGDATABASE:?En modo directo define PGDATABASE (y PGHOST, PGPORT, PGUSER, PGPASSWORD)}"
  ejecutar() { "$@"; }
  CX=()
fi
sql() { ejecutar psql "${CX[@]}" -v ON_ERROR_STOP=1 -X -q -At -d "$1" -c "$2"; }

if [ -z "$ARCHIVO" ]; then
  ARCHIVO=$(ls -1 "$DESTINO"/sentinel_[0-9]*_[0-9]*.dump 2>/dev/null | grep -E '[0-9]\.dump$' | sort -r | head -n1 || true)
  [ -n "$ARCHIVO" ] || { echo "No hay respaldos en $DESTINO" >&2; exit 1; }
fi
[ -f "$ARCHIVO" ] || { echo "No existe $ARCHIVO" >&2; exit 1; }

echo "==> Respaldo: $ARCHIVO"
if [ -f "$ARCHIVO.sha256" ]; then
  ( cd "$(dirname "$ARCHIVO")" && sha256sum -c "$(basename "$ARCHIVO").sha256" ) \
    || { echo "ERROR: la suma SHA-256 no coincide: el archivo esta danado. No se restaura." >&2; exit 1; }
else
  echo "AVISO: no hay archivo .sha256; solo se comprueba que pg_restore pueda leerlo."
fi
ejecutar pg_restore --list < "$ARCHIVO" > /dev/null \
  || { echo "ERROR: pg_restore no puede leer el archivo. No se restaura." >&2; exit 1; }

restaurar_en() {  # base destino
  ejecutar pg_restore "${CX[@]}" -d "$1" --no-owner --exit-on-error < "$ARCHIVO"
}

resumen() {  # base
  local t m v
  t=$(sql "$1" "SELECT count(*) FROM information_schema.tables WHERE table_schema='public'")
  m=$(sql "$1" "SELECT count(*) FROM mediciones")
  v=$(sql "$1" "SELECT coalesce(max(version),0) FROM schema_migraciones")
  echo "    tablas=$t  mediciones=$m  version_esquema=$v"
  [ "$t" -gt 0 ] && [ "$v" -gt 0 ]
}

if [ "$ACCION" = "--probar" ]; then
  TEMP="sentinel_simulacro_$$"
  trap 'sql postgres "DROP DATABASE IF EXISTS \"$TEMP\"" >/dev/null 2>&1 || true' EXIT
  echo "==> Simulacro en la base temporal $TEMP (la real no se toca)"
  sql postgres "CREATE DATABASE \"$TEMP\""
  restaurar_en "$TEMP"
  echo "==> Consultas de cordura"
  resumen "$TEMP" || { echo "ERROR: el respaldo restaurado no tiene los datos esperados." >&2; exit 1; }
  echo "SIMULACRO CORRECTO: el respaldo se puede restaurar."
  exit 0
fi

# --- Restauracion real ---
echo "ATENCION: esto REEMPLAZA la base '$BD' por el contenido del respaldo."
if [ "${CONFIRMAR:-}" != "RESTAURAR" ]; then
  read -r -p "Escribe RESTAURAR para continuar: " resp
  [ "$resp" = "RESTAURAR" ] || { echo "Cancelado."; exit 1; }
fi

echo "==> Respaldo de seguridad del estado actual (por si la restauracion no era lo correcto)"
RESPALDO_ETIQUETA=previo ./respaldo.sh || echo "AVISO: no se pudo respaldar el estado actual (puede estar danado); se continua."

COMPOSE=(docker compose -f docker-compose.yml)
[ -f docker-compose.proxy.yml ] && COMPOSE+=(-f docker-compose.proxy.yml)
if [ "$MODO" = "docker" ]; then
  echo "==> Deteniendo el backend"
  "${COMPOSE[@]}" stop backend
else
  echo "==> (modo directo) Detener el backend a mano si esta corriendo."
fi

echo "==> Recreando la base y restaurando"
sql postgres "SELECT pg_terminate_backend(pid) FROM pg_stat_activity WHERE datname='$BD' AND pid<>pg_backend_pid()" >/dev/null
sql postgres "DROP DATABASE IF EXISTS \"$BD\""
sql postgres "CREATE DATABASE \"$BD\""
restaurar_en "$BD"
echo "==> Comprobando"
resumen "$BD" || { echo "ERROR: la restauracion termino pero los datos no son los esperados." >&2; exit 1; }

if [ "$MODO" = "docker" ]; then
  echo "==> Levantando el backend"
  "${COMPOSE[@]}" start backend
  for i in $(seq 1 20); do
    if curl -fs "$BACKEND_URL/salud" > /dev/null; then echo "Backend responde en /salud."; break; fi
    sleep 2
    [ "$i" = 20 ] && { echo "ERROR: el backend no responde tras restaurar." >&2; exit 1; }
  done
fi
echo "RESTAURACION TERMINADA."
