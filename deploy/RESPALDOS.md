# Respaldo y recuperación

## Qué se respalda y dónde
- **Base de datos** (todo lo importante: viviendas, usuarios, mediciones, historial): `./respaldo.sh` hace `pg_dump`
  comprimido, lo **verifica** con `pg_restore --list`, guarda su SHA-256 y rota (7 diarios + 4 semanales).
- Programarlo: `15 3 * * *  cd /ruta/deploy && ./respaldo.sh >> respaldos/respaldo.log 2>&1`
- Copia fuera del servidor: `RESPALDO_REMOTO=usuario@otra-maquina:/respaldos/sentinel/ ./respaldo.sh` (rsync). Un
  respaldo en el mismo disco no protege si el servidor se pierde.
- `desplegar_vps.sh` hace un respaldo **antes** de cada actualización y se detiene si falla.
- Las fotos de la cámara (`datos_fotos`) son efímeras por diseño (14 días); no se respaldan.

## Escenarios
| Qué pasa | Qué ocurre | Cómo se reacciona |
|---|---|---|
| **Falla el servidor / Internet** | El hub sigue vigilando: sirena local, estado de armado en flash y eventos en una cola en flash. Al volver, reenvía en orden con su hora real; el backend ignora duplicados. Los C3 guardan hasta 64 eventos en RAM mientras no encuentran al hub. | Levantar el servidor (`./desplegar_vps.sh`, o `docker compose -f docker-compose.yml -f docker-compose.proxy.yml up -d`). Si el servidor se perdió por completo: instalar Docker, clonar el repo, copiar el último respaldo y `./restaurar.sh --en-produccion archivo.dump`. |
| **Se elimina la base de datos por error** | Datos perdidos hasta el último respaldo (máx. 24 h con el cron diario). | `./restaurar.sh --en-produccion` (usa el respaldo más reciente), o indicando el archivo. Los eventos que el hub tuvo en cola se reenvían solos. |
| **Archivos corruptos** (disco, copia dañada) | `respaldo.sh` verifica cada respaldo al crearlo; `restaurar.sh` revisa el SHA-256 y que `pg_restore` lo lea **antes** de tocar nada. | Usar el respaldo anterior. Archivo dañado = se rechaza, la base real no se toca. |
| **Actualización errónea de registros** (un UPDATE/DELETE mal hecho) | Los datos quedan mal desde ese momento. | Primero `./restaurar.sh --probar archivo` (simulacro, base temporal) y comparar; luego restaurar completo. Siempre queda un respaldo `_previo` del estado antes de restaurar. |
| **Migración de esquema que falla** | Cada migración corre en una transacción y se revierte completa; el backend no arranca con un esquema a medias. | Corregir el archivo de migración. Se hizo un respaldo justo antes del despliegue. |

## Simulacro (hacerlo cada cierto tiempo)
    ./restaurar.sh --probar          # restaura el último respaldo en una base temporal, consulta y la borra

## Límites declarados
- Pérdida máxima de datos (RPO) = intervalo entre respaldos (24 h con el cron diario). Para menos habría que archivar
  los WAL de PostgreSQL (recuperación a un punto en el tiempo); no está implementado.
- Detectar que el servidor cayó: el contenedor del backend tiene `healthcheck` (`docker ps --filter health=unhealthy`);
  para un aviso externo conviene un monitor gratuito de disponibilidad sobre `/salud`.
- Probado contra PostgreSQL 16 real en modo directo; el modo Docker (`docker exec`) no se pudo ejercitar en este entorno
  y debe ensayarse una vez en el VPS con `./restaurar.sh --probar`.
