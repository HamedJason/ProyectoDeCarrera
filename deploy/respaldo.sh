#!/usr/bin/env bash
# Respaldo de la base de datos de Sentinel Home.
#
# Uso (en el VPS, desde la carpeta deploy):   ./respaldo.sh
# Lo ideal es programarlo con cron, por ejemplo todos los dias a las 3:15:
#   15 3 * * *  cd /ruta/al/repo/deploy && ./respaldo.sh >> respaldos/respaldo.log 2>&1
#
# Que hace:
#   1. pg_dump en formato custom (comprimido) a un archivo temporal.
#   2. Lo VERIFICA leyendolo con pg_restore --list (un respaldo que no se puede leer no sirve).
#   3. Lo renombra, guarda su suma SHA-256 y aplica la rotacion (7 diarios + 4 semanales por omision).
#   4. Si se define RESPALDO_REMOTO, copia los respaldos a otra maquina (un respaldo en el mismo servidor no
#      protege contra la perdida del servidor).
#   Termina con codigo distinto de cero si cualquier paso falla, para que cron/monitor lo detecte.
#
# Variables (todas opcionales):
#   RESPALDO_DIR        carpeta destino (por omision ./respaldos)
#   RESPALDO_MODO       docker (por omision: usa el contenedor alarma_db) | directo (usa pg_dump local con PGHOST,
#                       PGPORT, PGUSER, PGDATABASE y PGPASSWORD; sirve para pruebas sin Docker)
#   CONTENEDOR_DB       nombre del contenedor de la base (alarma_db)
#   RESPALDO_DIARIOS    cuantos respaldos diarios conservar (7)
#   RESPALDO_SEMANALES  cuantos semanales conservar (4); se guarda uno por semana (el de los domingos)
#   RESPALDO_REMOTO     destino de rsync, por ejemplo usuario@otra-maquina:/respaldos/sentinel/
#   RESPALDO_ETIQUETA   texto que se agrega al nombre (lo usa restaurar.sh para el respaldo previo)
set -euo pipefail
cd "$(dirname "$0")"

DESTINO="${RESPALDO_DIR:-./respaldos}"
MODO="${RESPALDO_MODO:-docker}"
CONTENEDOR_DB="${CONTENEDOR_DB:-alarma_db}"
DIARIOS="${RESPALDO_DIARIOS:-7}"
SEMANALES="${RESPALDO_SEMANALES:-4}"
ETIQUETA="${RESPALDO_ETIQUETA:-}"

mkdir -p "$DESTINO/semanales"
SELLO="$(date +%Y%m%d_%H%M%S)"
NOMBRE="sentinel_${SELLO}${ETIQUETA:+_$ETIQUETA}.dump"
TMP="$DESTINO/.${NOMBRE}.parcial"
trap 'rm -f "$TMP"' EXIT

echo "[$(date '+%F %T')] Respaldo (${MODO}) -> ${DESTINO}/${NOMBRE}"

if [ "$MODO" = "docker" ]; then
  docker exec "$CONTENEDOR_DB" sh -c 'pg_dump -U "$POSTGRES_USER" -d "$POSTGRES_DB" -Fc' > "$TMP"
  docker exec -i "$CONTENEDOR_DB" pg_restore --list < "$TMP" > /dev/null
else
  pg_dump -Fc > "$TMP"
  pg_restore --list "$TMP" > /dev/null
fi

# Un archivo casi vacio es senal de fallo aunque pg_dump no haya reportado error
TAM=$(wc -c < "$TMP")
if [ "$TAM" -lt 1024 ]; then
  echo "ERROR: el respaldo pesa solo ${TAM} bytes; se descarta." >&2
  exit 1
fi

mv "$TMP" "$DESTINO/$NOMBRE"
( cd "$DESTINO" && sha256sum "$NOMBRE" > "$NOMBRE.sha256" )
chmod 600 "$DESTINO/$NOMBRE" "$DESTINO/$NOMBRE.sha256"
echo "OK: ${TAM} bytes, verificado con pg_restore --list."

# Semanal: el primero del domingo se conserva aparte, para poder volver mas atras de 7 dias
if [ -z "$ETIQUETA" ] && [ "$(date +%u)" = "7" ]; then
  cp -p "$DESTINO/$NOMBRE" "$DESTINO/$NOMBRE.sha256" "$DESTINO/semanales/"
fi

# Rotacion
rotar() {  # carpeta cuantos patron-de-nombre(grep -E)
  local carpeta="$1" conservar="$2" filtro="$3" f
  for f in $(ls -1 "$carpeta"/sentinel_[0-9]*_[0-9]*.dump 2>/dev/null | grep -E "$filtro" | sort -r | tail -n +"$((conservar + 1))" || true); do
    rm -f "$f" "$f.sha256"
  done
}
SIN_ETIQUETA='[0-9]\.dump$'
rotar "$DESTINO" "$DIARIOS" "$SIN_ETIQUETA"
rotar "$DESTINO/semanales" "$SEMANALES" "$SIN_ETIQUETA"
rotar "$DESTINO" 5 '_previo\.dump$'   # los respaldos de seguridad previos a una restauracion: se conservan los 5 ultimos

if [ -n "${RESPALDO_REMOTO:-}" ]; then
  echo "Copiando a ${RESPALDO_REMOTO}"
  rsync -a --delete-after "$DESTINO/" "$RESPALDO_REMOTO"
fi
echo "[$(date '+%F %T')] Respaldo terminado."
