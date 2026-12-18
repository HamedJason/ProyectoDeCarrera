# Guía de puesta en marcha

Despliegue de Sentinel Home: backend en un VPS con Docker, concentrador ESP32, nodos C3, aplicación web y, opcionalmente, la cámara.

**Regla de lectura:** cada bloque dice dónde se ejecuta.

- 🪟 **En tu PC (Windows)**: PowerShell o el Arduino IDE
- 🐧 **En el VPS (Linux)**: la ventana de SSH, ya conectado al servidor
- 🔌 **En una placa**: por el Monitor Serie del Arduino IDE (115200 baudios, "Nueva línea")

Qué hay en cada parte lo explica el [README](README.md). Esta guía es el orden para levantarlo y comprobarlo.

---

## Antes de empezar

- Usuario y contraseña (o llave) del VPS.
- El dominio: `sentinelhome.ddns.net`, apuntando a la IP del VPS. Con un DNS dinámico gratuito, confírmalo cuando el proveedor lo pida o el hostname se borra y las placas dejan de encontrar el servidor.
- Un ESP32 DevKit (concentrador), uno o más ESP32-C3 (nodos), sus sensores y un cable USB que transmita datos, no solo carga.

El VPS de este proyecto **comparte los puertos 80 y 443 con otro proyecto**: su proxy atiende `sentinelhome.ddns.net` por HTTPS y llega al backend por la red Docker `ochil_edge`. Por eso el backend se levanta siempre con dos archivos compose (`docker-compose.yml` y `docker-compose.proxy.yml`). Levantarlo solo con el primero lo desconecta del proxy y el dominio deja de responder.

---

## Paso 1 — Conectarte al VPS 🪟

```powershell
ssh usuario@sentinelhome.ddns.net
```

La primera vez pregunta si confías en el servidor: `yes`. Al escribir la contraseña no se ve nada; es normal. Sabrás que entraste cuando el texto antes del cursor cambie a `usuario@servidor:~$`.

## Paso 2 — Requisitos en el VPS 🐧

Se necesitan Docker con el plugin Compose y git:

```bash
docker --version && docker compose version && git --version
```

Si falta Docker: <https://docs.docker.com/engine/install/>. Confirma además que exista la red del proxy:

```bash
docker network ls | grep ochil_edge
```

Si no existe o se llama distinto, revisa `deploy/docker-compose.proxy.yml` (su cabecera dice cómo averiguar el nombre).

## Paso 3 — Subir el código

Desde tu PC (🪟), en la carpeta del proyecto, sube los cambios a tu repositorio remoto con `git push`. En el VPS (🐧), la primera vez:

```bash
git clone URL_DE_TU_REPOSITORIO ~/ProyectoDeCarrera
```

Las veces siguientes basta `git pull` (el script de despliegue ya lo hace).

## Paso 4 — Configurar `deploy/.env` 🐧

```bash
cd ~/ProyectoDeCarrera/deploy
cp .env.example .env
nano .env
```

Cambia como mínimo:

| Variable | Qué poner |
|---|---|
| `POSTGRES_PASSWORD` | Contraseña propia, solo letras y números. |
| `DEVICE_TOKEN` | Token global antiguo. Las placas usarán un token `hv_...` por vivienda (paso 6), pero esta variable debe existir. |
| `NTFY_TOPIC` | Opcional: un tema largo y difícil de adivinar (20 caracteres o más) para avisos extra por ntfy. Vacío = sin ntfy. |

El archivo `.env` **nunca** se sube a git. Las variables de la cámara están en el paso 11; las demás (fotos, vista en vivo, registro abierto) vienen con valores por omisión razonables y la lista completa está comentada en `.env.example`.

## Paso 5 — Desplegar 🐧

```bash
cd ~/ProyectoDeCarrera/deploy
./desplegar_vps.sh
```

El script hace, en orden: `git pull`, verifica que exista la red `ochil_edge`, **respalda la base** (si falla, no actualiza), construye y levanta con los dos compose, espera al backend y prueba el acceso local y el público (`https://sentinelhome.ddns.net/auth/estado`). Termina con `Conectado a sentinelhome.ddns.net: OK` o explica qué falló.

Lo mismo a mano:

```bash
docker compose -f docker-compose.yml -f docker-compose.proxy.yml up -d --build
docker compose -f docker-compose.yml -f docker-compose.proxy.yml ps
curl -s http://localhost:8080/salud
```

`/salud` debe responder con el servicio y la base conectados. El puerto 8080 solo escucha en `127.0.0.1`: desde fuera del servidor se entra únicamente por HTTPS.

Las tablas se crean solas al arrancar (migraciones en `backend/migraciones/`, cada una en una transacción).

## Paso 6 — Crear la cuenta y la vivienda

Abre `https://sentinelhome.ddns.net/` en el teléfono o la PC.

1. **Crea tu cuenta.** La primera cuenta hereda las viviendas que ya existan; después el registro se cierra y otras personas entran con un código de invitación (engranaje → Vivienda → Administrar). `REGISTRO_ABIERTO=true` en `.env` lo abre para cualquiera.
2. **Genera el token de los dispositivos:** engranaje de la tarjeta de estado → Vivienda → Administrar → *Generar token nuevo*. Guarda el `hv_...`; es el que usa el concentrador.

Para instalarla como app: en Android, menú del navegador → *Agregar a la pantalla de inicio*; en iPhone, botón de compartir de Safari → *Añadir a pantalla de inicio* (necesario para recibir notificaciones push en iPhone). Para cambiar de vivienda, se hace desde la propia aplicación.

## Paso 7 — Probar el servidor sin hardware

Con el simulador (cualquier PC con Node 18 o superior):

```powershell
node pruebas/simular.js --url https://sentinelhome.ddns.net --token hv_XXXX registro
```

Deben aparecer un nodo y tres sensores con la etiqueta "Nuevo". Con la casa armada, el modo `alarma` debe mandar el push. Todos los modos están descritos en la cabecera de `simular.js`. Si falla: token o URL incorrectos.

---

## Paso 8 — Cargar y configurar el concentrador 🪟

### 8.1 Preparar el Arduino IDE

1. Instala el Arduino IDE desde <https://www.arduino.cc/en/software>.
2. **Archivo → Preferencias → URLs adicionales de tarjetas**:
   `https://raw.githubusercontent.com/espressif/arduino-esp32/gh-pages/package_esp32_index.json`
3. **Herramientas → Placa → Gestor de tarjetas**: instala `esp32` de Espressif.
4. **Herramientas → Gestionar librerías**: instala **ArduinoJson versión 7** (con la 6 no compila).

### 8.2 Cargar y configurar

Abre `firmware/nodo_sensor/nodo_sensor.ino`, placa *ESP32 Dev Module*, y cárgalo. Abre el Monitor Serie y escribe, uno por uno:

```
wifi nombre de tu red wifi
clave password de tu wifi
token hv_XXXX
servidor https://sentinelhome.ddns.net
```

El `servidor` va sin diagonal al final y, para este despliegue, es la dirección HTTPS sin puerto. Todo queda guardado en la flash: no hace falta recompilar para cambiar de red o de casa. El ESP32 solo usa redes de 2.4 GHz.

Comandos del concentrador:

| Comando | Para qué |
|---|---|
| `ver` | Muestra la configuración, el armado, la hora y la cola (la clave y el token salen ocultos). |
| `wifi`, `clave`, `conectar` | Red; `conectar` reintenta con lo guardado. |
| `wifi desconectar` / `wifi conectar` | Corta el Wi-Fi sin reconectarse solo, y lo vuelve a conectar. Sirve para probar sin red sin apagar nada; al reiniciar vuelve a conectarse. |
| `token`, `servidor`, `vivienda` | Destino. `vivienda` solo con el token global antiguo. |
| `emparejar` | Abre 2 minutos para enlazar C3 (`emparejar cancelar` la cierra). Igual que mantener **BOOT** 3 s. |
| `nodos`, `olvidarnodos` | Lista o borra los C3 emparejados. |
| `llave mostrar`, `llave nueva`, `llave borrar` | Llave de cifrado (o 32 dígitos hex para fijarla). |
| `borrar`, `reiniciar`, `ayuda` | Borra todo lo guardado y reinicia; reinicia; lista los comandos. |

**Qué debe verse:** `[WiFi] Conectado`, `[ESP-NOW] Escuchando` y, cada ~30 s, el latido al servidor con `codigo=200`. `401` o `403` = token incorrecto; `codigo=-1` = no llega al servidor (URL o red). En la aplicación, el aviso "El concentrador no se comunica" debe desaparecer. Si hay fallos de red, el concentrador pausa sus llamadas 15 s y lo anuncia con `[Red] Sin respuesta del servidor…`; no es un error del firmware.

### 8.3 La salida de la sirena

El concentrador activa el **GPIO 4** cuando suena la alarma y mueve el LED de la placa (GPIO 2) con ella. La bocina de 12 V **no** se conecta a un GPIO: pasa por un relevador o un MOSFET con su fuente independiente.

| ESP32 | Relevador |
|---|---|
| GPIO 4 | IN |
| 5V o VIN | VCC |
| GND | GND |

La bocina se alimenta de la fuente de 12 V a través de los contactos del relevador; el ESP32 solo abre y cierra. "Probar la sirena" en el engranaje de ajustes debe activarla. Si solo se oye un clic, el buzzer es pasivo.

El concentrador activa la sirena **antes** de cualquier llamada de red, así que no depende de Internet. La sirena y la red corren en tareas separadas (una para el pin de la sirena, otra para todo lo que va al servidor), por eso una espera de red ya no corta el sonido. La sirena suena **continua**; si prefieres pulsos, pon `SALIDA_INTERMITENTE = true` en `nodo_sensor.ino`. Lo que sí puede tardar hasta ~1 s es obedecer un cambio hecho desde la aplicación (por ejemplo silenciar), porque consulta el estado cada 1 s.

El monitor serie muestra cuánto tarda cada paso: `[Tiempo] Evento procesado … ms`, `[Alarma] … latencia=… desde_el_evento=… ms` y `[Tiempo] Del paquete al servidor: … ms`. Si algo vuelve a tardar, copia esas líneas.

---

## Paso 9 — Nodos C3

Cada ESP32-C3 lee **un** sensor: un contacto MC-38 (puerta o ventana) o un PIR AM312 (movimiento), en el **GPIO 4**. En `nodo_c3.ino` se elige con `USA_CONTACTOS` (por omisión) o `USA_PIR`. Evita los GPIO 2, 8 y 9 (arranque) y 18 y 19 (USB).

### 9.1 Cableado

**MC-38.** Es un contacto seco sin polaridad. Hay dos formas de conectarlo y el firmware debe coincidir con la que uses (`PULLUP_EXTERNO` en `nodo_c3.ino`):

| Montaje | Conexión | `PULLUP_EXTERNO` |
|---|---|---|
| Con resistencia soldada | Resistencia pull-up de GPIO 4 a 3V3, y el MC-38 entre GPIO 4 y GND | `true` (valor actual del repositorio): el pin es entrada simple y la elevación es la resistencia externa |
| Directo | El MC-38 entre GPIO 4 y GND, sin resistencia | `false`: usa la resistencia interna del chip |

En ambos casos se lee **1 con la puerta abierta** (imán lejos) y **0 con la puerta cerrada**. La parte con cable va en el marco y el imán en la puerta, a menos de 1 cm cuando está cerrada. El montaje directo gasta unos 70 µA con la puerta cerrada, aceptable con baterías.

Si el contacto "a veces funciona y a veces no", comprueba antes de culpar al código:

1. Que `PULLUP_EXTERNO` corresponda a tu montaje y que sea **esa copia del sketch** la que cargaste (si abres el `.ino` desde otra carpeta, no es la del repositorio).
2. La prueba mínima, sin el firmware del proyecto (Monitor Serie a 115200):

   ```cpp
   void setup() { Serial.begin(115200); pinMode(4, INPUT_PULLUP); }
   void loop() { Serial.println(digitalRead(4)); delay(200); }
   ```

   Debe imprimir `1` con el imán lejos y `0` cerca. Si esto es estable, el problema está en el montaje de la resistencia o en el sketch cargado.
3. Una resistencia de 1 MΩ hace la lectura muy sensible al ruido y a las puntas del multímetro; mide con el contacto instalado. Si las puntas del multímetro juntas no dan ~0 Ω, el multímetro o las puntas mienten.
4. En el Monitor Serie del C3, al mover el imán deben salir las líneas `[Contacto] … ABIERTO` y `CERRADO`.

**AM312 (PIR).** VCC a 3V3 (o 5V), OUT al GPIO 4, GND a GND. Su salida es de 3.3 V: va directo, sin divisor. Su retardo es fijo (~2 s) y el firmware agrega un bloqueo de 8 s entre eventos de movimiento. Al encender tarda unos 45 s en estabilizarse (el firmware ignora ese lapso).

### 9.2 Cargar el firmware

Placa *ESP32C3 Dev Module*, con **USB CDC On Boot: Enabled** si quieres ver el Monitor Serie. No hay nada que editar: el sketch no lleva MAC, red ni llave.

### 9.3 Emparejar (sin teclear nada en los C3)

1. **Reinicia el concentrador sin nodos emparejados.** Abre solo la ventana de emparejar durante **10 minutos** y el LED de la placa parpadea rápido mientras esté abierta.
2. **Enciende los C3.** Cada uno pide la llave de cifrado al concentrador, la guarda, se reinicia y se enlaza. En el concentrador verás `[Emparejar] Llave entregada al C3 …` y `[Emparejar] Nodo enlazado: c3-xxxxxx`.
3. Los eventos aparecen como `[ESP-NOW] evento de c3-xxxxxx: …` y los nodos y sensores salen solos en la aplicación (en ~30 s, como "Nuevo").

Después, conectar corriente es todo: un C3 ya enlazado encuentra al concentrador solo, aunque cambie el canal del router.

**Agregar otro C3 después.** El concentrador ya tiene nodos, así que no abre la ventana solo: mantén **BOOT** 3 s (o escribe `emparejar`); el LED parpadea 2 minutos. Enciende el C3 nuevo en ese lapso. Máximo **6 C3 por concentrador** y hasta 6 contactos por C3 (no con el PIR; se añaden pines a `PINES_CONTACTOS`).

| Quiero | Hago |
|---|---|
| Llevar un C3 a otro concentrador | En el C3: `fabrica` (borra concentrador y llave y reinicia). Luego abre la ventana en el otro concentrador. |
| Borrar todos los C3 del concentrador | `olvidarnodos` en el concentrador. |
| Ver quién está emparejado | `nodos` en el concentrador, `ver` en el C3. |
| Cambiar la llave de todo el sistema | `llave nueva` en el concentrador, `olvidarnodos`, y `fabrica` en cada C3. |

Comandos del C3 por el Monitor Serie: `ver`, `olvidar` (volver a emparejar), `llave`, `fabrica`, `reiniciar`.

### 9.4 Cómo se comporta el C3

- **Normalmente duerme** con la radio apagada y despierta por el sensor o por su latido (cada 60 s con contacto, 20 s con PIR).
- **Cada evento se manda con confirmación** y hasta 3 reintentos. Si el concentrador no contesta, el evento se guarda en una cola en RAM de **64 eventos** (si se llena, se descarta el más antiguo).
- **Para encontrar al concentrador** prueba primero el último canal conocido y barre los 13 canales cada 4.º intento (cada 2.º si hay eventos pendientes). Con eventos pendientes reintenta cada **10 s o menos**; sin pendientes espacia los intentos hasta 60 s. Mientras no lo encuentra **duerme** entre intentos, no se queda despierto. El log muestra `[Cola] N eventos esperan al concentrador. Proximo intento en X s.` y, al reencontrarlo, `[Cola] Enlace recuperado: se envian los N eventos que esperaban.` seguido de un `[Envio] … (en cola: M)` por cada uno.
- **Sin concentrador guardado** (recién fabricado) busca despierto unos 3 minutos para dejar usar el Monitor Serie y luego duerme entre intentos de hasta 20 s. Para usar sus comandos pasado ese tiempo, reinícialo.
- **Límite:** la cola vive en RAM. Si el C3 se reinicia o se queda sin batería con eventos pendientes, se pierden. Los eventos que el concentrador ya recibió, en cambio, están a salvo en su cola en flash.

Para probarlo: apaga el concentrador, abre y cierra el contacto varias veces y enciende el concentrador. Deben llegar en menos de un minuto y quedar en el historial. Si no llegan, guarda el log del C3 durante la prueba (¿salió `[Cola] N eventos esperan…`? ¿se reinició el C3?).

### 9.5 Cifrado

El tráfico ESP-NOW va cifrado (AES-CCM) y cada evento lleva una firma y un número de secuencia: un paquete falsificado o repetido se descarta. Todas las claves salen de una **llave maestra de 16 bytes** que el concentrador genera al azar la primera vez que arranca; no hay claves en el código.

La llave llega al C3 por radio durante la ventana de emparejar: ambos generan claves efímeras (ECDH P-256), derivan un secreto común y el concentrador manda la llave cifrada y autenticada.

**Limitación honesta.** El primer emparejamiento confía en quien conteste primero. Un atacante presente justo mientras la ventana está abierta, y que se adelante al concentrador real, podría entregarle una llave suya al C3. Por eso la ventana solo está abierta cuando tú la abres (o los primeros 10 minutos con cero nodos). Ya emparejado, no se puede suplantar al concentrador sin la llave. Para producción se cambiaría por un código impreso o un QR en cada nodo.

**Llave a mano (alternativa).** Con `RECIBIR_LLAVE_AUTOMATICA = false` en el C3 y `ENTREGAR_LLAVE_AUTOMATICA = false` en el concentrador: `llave mostrar` en el concentrador y `llave <32 dígitos hexadecimales>` en el C3. Trátala como una contraseña y no la subas al repositorio. Si el C3 dice `Este firmware no trae ECDH`, tu core de ESP32 no incluye esa parte de mbedtls y hay que usar esta alternativa.

**Si el C3 no se empareja:** que la ventana esté abierta (LED parpadeando o `ver` con `Emparejar: abierta`), que esté a pocos metros, y que su monitor muestre `[Llave] Sin llave: se pide al concentrador`.

---

## Paso 10 — Probar el sistema completo

Con la casa **armada** desde la aplicación:

| Prueba | Resultado esperado |
|---|---|
| Abrir el contacto | Suena la sirena y el estado cambia en la aplicación en ~1 s (la página consulta cada segundo). Llega el push. |
| Cerrar y abrir otra vez | Dos eventos nuevos en el historial. |
| Apagar el C3 y esperar ~2 min | Llega "Un nodo dejó de responder". |
| Apagar el concentrador ~3 min | Llega "Concentrador sin conexión". |
| Quitar Internet al concentrador (apagar el router) y abrir el contacto | La sirena suena sin red; `ver` muestra la cola en flash; al volver la red los eventos llegan con la hora a la que ocurrieron. |

Las pruebas formales con medición, con tablas para llenar, están en `pruebas/PRUEBAS.md` y `pruebas/PROTOCOLO_PP05_PP07.md`. Para medir tiempos contra el servidor: `node pruebas/medir_tiempos.js --url https://sentinelhome.ddns.net --token hv_XXXX`.

**Notificación con foto.** Con la casa armada, al sonar la alarma el servidor manda el aviso de inmediato y, cuando la cámara sube la primera foto, un segundo aviso "ALARMA: foto de la cámara". La imagen va en una URL firmada que caduca a los 15 minutos. Android y escritorio muestran la foto en la notificación; iPhone no: al tocarla se abre la app y la foto está en el historial.

**Modales.** La pantalla principal es corta: el engranaje abre los ajustes (modo silencioso, avisos, vivienda, probar la sirena), "Ver galería" en la tarjeta de la cámara abre las fotos y los eventos que detectó, y la franja "Historial" abre la línea de tiempo completa.

---

## Paso 11 — Cámara (opcional)

Mercusys MC210 → ESP32-S3 con el firmware `esp32_nat_router` → túnel WireGuard → VPS. El ESP32-S3 solo reenvía paquetes; el backend pide fotos (RTSP) y eventos (ONVIF) por el túnel. Orden y comandos completos en `firmware/puente_camara_s3/README.md`; la detección y sus variables, en `backend/onvif/README.md`.

1. Montar el puente (flashear el S3, crear la cuenta de la cámara en su app, `instalar_wireguard.sh` en el VPS, pegar `set_vpn` en el ESP32). Verificar con `bash firmware/puente_camara_s3/vps/verificar_puente.sh`.
2. En `deploy/.env` del VPS (la clave nunca se pega en un chat ni se sube a git):

   ```
   ONVIF_ACTIVO=1
   ONVIF_VIVIENDA_ID=casa-001
   ONVIF_USUARIO=...
   ONVIF_CLAVE=...
   ONVIF_SIRENA=persona
   ONVIF_ALERTAR=persona,movimiento
   CAMARA_RTSP_ACTIVO=1
   ```

3. Reconstruir **con los dos compose**:

   ```bash
   cd ~/ProyectoDeCarrera/deploy
   docker compose -f docker-compose.yml -f docker-compose.proxy.yml up -d --build backend
   docker logs --tail 30 alarma_backend
   ```

En la aplicación: "Tomar foto" aparece en la galería en pocos segundos; "Ver en vivo" corta solo a los 5 minutos o sin espectadores. Si la clave de la cámara está mal, ffmpeg responde `401 Unauthorized`.

---

## Actualizar el despliegue 🐧

```bash
cd ~/ProyectoDeCarrera/deploy
./desplegar_vps.sh
```

Si cambiaste el **frontend**, antes hay que compilarlo en tu PC (`cd frontend-web && npm run build`) y subir `backend/publico`; el VPS no necesita Node para eso. Los respaldos de la base y cómo restaurarlos están en `deploy/RESPALDOS.md`.

## Problemas comunes

| Síntoma | Causa | Solución |
|---|---|---|
| `curl` en PowerShell da error raro | `curl` es alias de otro comando | Usa `curl.exe` |
| `unmatched close brace/bracket` | PowerShell se comió las comillas del JSON | Haz el POST desde el SSH o antepón `--%` |
| El dominio dejó de responder tras actualizar | Se levantó el backend sin `docker-compose.proxy.yml` y salió de la red del proxy | Repetir el `up -d --build` con **los dos** archivos compose |
| `desplegar_vps.sh` dice que no existe `ochil_edge` | Cambió el nombre de la red del proxy | `docker network ls` y ajustar `docker-compose.proxy.yml` |
| No compila, error en `JsonDocument` | ArduinoJson versión 6 | Instala la versión 7 |
| `codigo=-1` en el monitor del concentrador | URL con diagonal final, sin Wi-Fi, sin hora NTP o sin ruta al servidor | Quita la diagonal, revisa `ver` (hora sincronizada) y la red |
| `codigo=401` o `403` | El token de la placa no coincide con el del servidor | `ver` para ver el inicio del token y, si hace falta, `token hv_...` |
| Error de certificado | Hora no sincronizada o cambió la cadena de Let's Encrypt | Revisar la hora; si cambió la raíz, actualizar `raiz_tls.h` |
| El ESP32 no aparece en Puerto | Falta driver USB o el cable es solo de carga | Driver CP2102 o CH340, otro cable |
| No conecta al Wi-Fi | Red de 5 GHz | Usa la de 2.4 GHz |
| El C3 no encuentra al concentrador | Sin ventana de emparejar o concentrador apagado | Ver el paso 9.3 y el log del C3 |
| El contacto MC-38 falla a ratos | `PULLUP_EXTERNO` no coincide con el montaje, o la resistencia mal soldada | Paso 9.1: prueba mínima y lecturas |
| Los eventos del C3 no llegan tras un corte del concentrador | Se esperó menos de un minuto, o el C3 se reinició (la cola está en RAM) | Esperar y revisar el log del C3; ver 9.4 |
| `alarma_backend` reiniciándose | Contraseña de Postgres con caracteres raros | Solo letras y números en `.env` |
| Fotos o video con `401 Unauthorized` | Usuario o clave de la cámara incorrectos | Corregir `ONVIF_USUARIO` y `ONVIF_CLAVE` y reconstruir |

### Comandos útiles en el VPS 🐧

```bash
cd ~/ProyectoDeCarrera/deploy
C="docker compose -f docker-compose.yml -f docker-compose.proxy.yml"

$C ps                    # estado de los servicios
$C logs -f backend       # registros en vivo (Ctrl+C para salir)
$C restart backend       # reiniciar solo el backend
$C up -d --build         # levantar de nuevo tras cambiar código
./respaldo.sh            # respaldo de la base ahora
```

`$C down` detiene todo; los datos están en volúmenes y se conservan.
