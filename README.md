# Sentinel Home — Sistema escalable de seguridad residencial

Jason A. Hamed Valdez - 1290897

Sistema de alarma para una vivienda: sensores inalámbricos de apertura (MC-38) y de movimiento (AM312), un concentrador
con sirena, una cámara y una aplicación web instalable (PWA) para armar, vigilar y recibir avisos.

> **Para ponerlo en marcha, seguir [PASOS.md](PASOS.md).** Tiene el orden de despliegue, la configuración de las placas,
> la verificación de cada etapa y una tabla de fallas comunes.

## Cómo funciona

```
 Nodo C3 (sensor) ──ESP-NOW cifrado──►  Concentrador ESP32 ──HTTPS──►  Backend (Node + Express) ──► PostgreSQL
 MC-38 / AM312       sin Wi-Fi, 2.4 GHz   (sirena local)                 en el VPS, detrás de Caddy
 duerme casi siempre                              ▲                              │
                                                  └─ consulta el estado cada 1 s ┤
                                                                                 ▼
 Cámara MC210 ─Wi-Fi─► ESP32-S3 (NAT + WireGuard) ──túnel──► Backend (ONVIF + RTSP/ffmpeg)    App web (Vue 3, PWA)
```

- **Nodos C3** leen el contacto o el PIR y mandan cada evento por ESP-NOW (cifrado con AES-CCM y firmado con HMAC). No usan
  Internet ni Wi-Fi: duermen con la radio apagada y despiertan por el sensor o por un latido.
- **El concentrador** es la única placa con Wi-Fi. Decide localmente si suena la sirena (**la alarma suena aunque no haya
  Internet**) y reporta al backend por HTTPS validando el certificado.
- **El backend** guarda los eventos, el estado de armado y el historial, manda las notificaciones push y coordina la cámara.
- **La aplicación web** muestra el estado, los sensores, el historial y la cámara; consulta el servidor cada segundo.
- **La cámara** MC210 se conecta a un ESP32-S3 que la lleva por un túnel WireGuard hasta el VPS. El video no se guarda: solo
  fotos bajo demanda y vista en vivo temporal.

### Qué pasa cuando falla algo

| Situación | Comportamiento |
|---|---|
| Se pierde Internet pero el Wi-Fi sigue | La sirena suena de inmediato y de forma continua: tiene su propia tarea y ninguna espera de red la detiene. Los eventos se guardan en una cola en la flash del concentrador (hasta 4,000) y se reenvían en orden con su hora real cuando vuelve la red. Tras un fallo de red el concentrador deja de enviar registros durante 15 s; el aviso de alarma ignora esa pausa y se reintenta cada segundo. |
| Se va la luz del concentrador | La cola en flash y el estado de armado sobreviven; al volver arranca con el último estado conocido. |
| El concentrador no está disponible | Cada C3 conserva hasta **64 eventos** en RAM (el más antiguo se descarta si se llena), vuelve a buscar el concentrador (primero en el último canal conocido; con eventos pendientes barre los 13 canales cada 2.º intento, y sin ellos cada 4.º) y reintenta cada 10 s o menos mientras tenga eventos pendientes. Al reencontrarlo los envía. Entre intentos duerme. Si el C3 se reinicia o se queda sin batería, esa cola en RAM se pierde. |
| El backend no responde | El concentrador sigue vigilando y encolando; el aviso "Concentrador sin conexión" llega cuando el servidor deja de recibir sus latidos. |
| Un C3 se apaga | Tras unos 2 minutos sin latido el backend manda "Un nodo dejó de responder". |

## Hardware

| Componente | Modelo | Cantidad |
|---|---|---|
| Concentrador | ESP32 DevKit | 1 |
| Nodos inalámbricos | ESP32-C3 SuperMini | 8 |
| Cámara | Mercusys MC210 (RTSP / ONVIF) | 1 |
| Puente de la cámara | ESP32-S3 con el firmware `esp32_nat_router` (WireGuard hacia el VPS) | 1 |
| Sensores de apertura | MC-38 con cable | 10 |
| Interruptores reed | MKA-0710 | 10 |
| Sensores de movimiento | PIR AM312 | 4 |
| Salida audible | Mini bocina 12 V PS-89 | 1 |

- El contacto MC-38 se conecta al **GPIO 4** del C3 (el firmware está configurado para ese pin). Con la resistencia pull-up
  externa soldada, `PULLUP_EXTERNO = true`; con el contacto directo entre GPIO 4 y GND se pone `false` y se usa la
  resistencia interna. Detalle y comprobación en [PASOS.md](PASOS.md).
- El PIR AM312 trabaja entre 2.7 y 12 V con salida de 3.3 V, así que va directo al GPIO. Su retardo es fijo y necesita unos
  45 s de estabilización al encender.
- La bocina de 12 V **no** se conecta a un GPIO: la salida del concentrador (GPIO 4) maneja un relevador o un MOSFET con
  fuente independiente. El GPIO 2 es el LED de estado.

## Estructura del repositorio

```
ProyectoDeCarrera/
├── firmware/
│   ├── nodo_sensor/            Concentrador (nodo_sensor.ino) con sus módulos: cola_flash.h (cola en flash con CRC),
│   │                           emparejado.h (emparejado ECDH), pausa_red.h (pausa tras fallos), raiz_tls.h (raíces ISRG)
│   ├── nodo_c3/nodo_c3.ino     Nodos sensores (+ emparejado.h compartido)
│   ├── puente_camara_s3/       Puente WireGuard de la cámara: comandos del ESP32-S3 y scripts del VPS
│   └── pruebas_host/           Pruebas en la PC de la cola, la pausa de red y el emparejado (bash correr.sh)
├── backend/
│   ├── server.js               API: mediciones, sensores, estado, alarma, comandos, push
│   ├── auth.js                 Cuentas, sesiones, viviendas, miembros e invitaciones
│   ├── camara.js, camara_rtsp.js, eventos_camara.js   Fotos, vista en vivo y detección de la cámara
│   ├── onvif/                  Cliente ONVIF (eventos de persona y movimiento)
│   ├── migraciones/            Cambios de esquema versionados, se aplican solos al arrancar
│   ├── publico/                Frontend ya compilado (lo sirve Express)
│   ├── test/                   Pruebas del backend (npm test)
│   └── .env.example            Variables para correr el backend en local
├── frontend-web/               Aplicación Vue 3 + Vite; `npm run build` escribe en backend/publico
├── deploy/                     Docker Compose (base de datos y backend), proxy, respaldos y desplegar_vps.sh
├── pruebas/                    Simulador de dispositivos, medición de tiempos, verificación de HTTPS y protocolos de prueba
├── frontend/                   Prototipo antiguo en React Native/Expo. Ya no se usa; lo reemplazó frontend-web
├── proteus/                    Simulación del circuito (Taller 9)
└── docs/                       Talleres 1 a 10 y los diagramas
```

## Instalación y despliegue

Todo el detalle, con comandos desde Windows y verificación de cada paso, está en **[PASOS.md](PASOS.md)**. Resumen:

**VPS.** El backend y la base de datos corren en Docker. El VPS ya tiene un proxy en los puertos 80 y 443 que da el HTTPS
de `sentinelhome.ddns.net`, por eso se usan **siempre los dos archivos compose**:

```bash
cd deploy
cp .env.example .env     # cambiar POSTGRES_PASSWORD y DEVICE_TOKEN
./desplegar_vps.sh       # respalda, actualiza, levanta y verifica el acceso público
# equivalente manual:
docker compose -f docker-compose.yml -f docker-compose.proxy.yml up -d --build
```

**Backend en local, para desarrollo** (necesita PostgreSQL y el `.env` de `backend/`):

```bash
cd backend
npm install
cp .env.example .env
npm start
npm test          # pruebas con PostgreSQL en memoria (PGlite)
```

**Frontend.** Se compila y el resultado queda en `backend/publico`, que es lo que sirve el backend:

```bash
cd frontend-web
npm install
npm run dev       # desarrollo en http://localhost:5173
npm run build     # escribe en ../backend/publico (hay que subir esa carpeta)
```

**Firmware.** Arduino IDE con el soporte de placas ESP32 y la librería **ArduinoJson 7** (solo el concentrador). Se carga
`nodo_sensor.ino` en el ESP32 DevKit y `nodo_c3.ino` en cada C3 (con *USB CDC On Boot* activado para ver el Monitor Serie).
Ambos se configuran por el Monitor Serie a 115200 y guardan todo en flash.

**Pruebas del firmware en la PC:** `bash firmware/pruebas_host/correr.sh`.

## API

La aplicación usa una cookie de sesión (`sid`); los dispositivos mandan el token de su vivienda (`hv_...`) en el encabezado
`X-Device-Token`.

| Grupo | Rutas |
|---|---|
| Salud y sistema | `GET /salud`, `GET /configuracion` |
| Cuentas | `GET /auth/estado`, `POST /auth/registro`, `POST /auth/entrar`, `POST /auth/salir`, `GET /auth/yo`, `POST /auth/clave` |
| Viviendas | `GET/POST /viviendas`, `PATCH/DELETE /viviendas/:id`, `POST /viviendas/:id/token`, `GET /viviendas/:id/miembros`, `DELETE /viviendas/:id/miembros/:uid`, `POST /viviendas/:id/invitaciones`, `POST /invitaciones/aceptar` |
| Mediciones y sensores | `POST/GET /mediciones`, `GET /mediciones/ultima`, `GET/POST /sensores`, `PATCH/DELETE /sensores/:id` |
| Alarma y estado | `GET/POST /estado`, `POST /alarma`, `POST /limpiar`, `GET /acciones`, `GET/POST /comando` |
| Nodos | `POST /nodos/latido` |
| Cámara | `GET /camara/tarea`, `POST /camara/foto`, `POST /camara/cuadro`, `GET /camara/estado`, `POST /camara/solicitar`, `GET /fotos`, `GET/DELETE /fotos/:id`, `POST /camara/vivo/iniciar`, `POST /camara/vivo/detener`, `GET /camara/vivo`, `GET /camara/eventos`, `GET /camara/deteccion` |
| Notificaciones | `GET /push/clave`, `POST /push/suscribir`, `POST /push/cancelar`, `POST /push/prueba`, `POST /push/recibido` |

Las notificaciones son Web Push (claves VAPID) y, opcionalmente, ntfy.

### Ejemplo de medición válida

```json
{
  "vivienda_id": "casa-001",
  "zona": "entrada",
  "nodo_id": "c3-71acfc",
  "sensor_id": "c3-71acfc-gpio4",
  "variable": "estado_puerta",
  "valor": 1,
  "unidad": "estado"
}
```

Si falta un campo obligatorio o `valor` no es numérico, la API responde `400` y enumera los problemas encontrados.

## Seguridad

- HTTPS de extremo a extremo: el concentrador valida el certificado contra la raíz ISRG (Let's Encrypt) y exige la hora por
  NTP. El puerto del backend (8080) solo escucha en `127.0.0.1`.
- ESP-NOW cifrado y firmado. La llave se entrega sola al emparejar (ECDH P-256): ventana de 10 minutos cuando el
  concentrador no tiene nodos, o 2 minutos al mantener BOOT 3 s. Máximo 6 C3 por concentrador.
- Cuentas con contraseña (scrypt), sesión por cookie, viviendas con miembros e invitaciones. El registro abierto está
  apagado por omisión.
- La clave de la cámara, las llaves de WireGuard y el `.env` viven solo en el servidor y no se suben a git.

## Estado

El sistema funciona de extremo a extremo con hardware real: nodos C3 emparejados con el concentrador, sirena, backend
desplegado con HTTPS, aplicación instalable con avisos push y cámara por el túnel WireGuard. Las pruebas formales con
medición (PP-05 y PP-07) tienen su protocolo en [pruebas/PROTOCOLO_PP05_PP07.md](pruebas/PROTOCOLO_PP05_PP07.md) y sus
tablas de resultados siguen vacías hasta ejecutarlas.

Límites conocidos:

- La cola de eventos de un C3 vive en RAM: aguanta cortes del concentrador pero no un reinicio del propio C3.
- El concentrador consulta el estado cada 1 s, así que un cambio hecho desde la aplicación (por ejemplo silenciar la
  alarma) puede tardar ese intervalo en llegar a la sirena.
- El respaldo de la base se hace cada 24 h (ver [deploy/RESPALDOS.md](deploy/RESPALDOS.md)).
- Los archivos `.ino` se prueban en el hardware; en la PC solo corren las pruebas de los módulos (`pruebas_host`).
