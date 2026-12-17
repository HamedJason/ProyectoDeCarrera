# Guía de puesta en marcha

Despliegue en un VPS propio con Docker, desde una computadora con Windows.

**Regla de lectura:** cada bloque dice dónde se ejecuta.

- 🪟 **En tu PC (Windows)** — se escribe en PowerShell o en el Arduino IDE
- 🐧 **En el VPS (Linux)** — se escribe en la ventana de SSH, ya conectado al servidor

Casi todo ocurre en el VPS. Windows solo se usa para conectarse, hacer pruebas y
cargar el firmware.

Tiempo estimado: 45 a 60 minutos la primera vez.

---

## Antes de empezar

Ten a la mano:

- El usuario y la contraseña (o llave) de tu VPS
- El dominio: `privadaochil.ddns.net`
- La placa ESP32 y un cable USB que transmita datos, no solo carga

Un aviso sobre NO-IP: si tu cuenta es gratuita, el hostname se borra si no lo
confirmas cada 30 días. Si se borra a mitad del semestre, el ESP32 deja de
encontrar el servidor. Pon un recordatorio mensual.

---

## Paso 1 — Conectarte al VPS 🪟

Windows 10 y 11 ya traen SSH, no necesitas PuTTY.

Abre **PowerShell** (tecla Windows, escribe `powershell`, Enter) y ejecuta,
cambiando `usuario` por el tuyo:

```powershell
ssh usuario@privadaochil.ddns.net
```

La primera vez pregunta si confías en el servidor. Escribe `yes` y Enter.
Luego pide la contraseña. **Al escribirla no se ve nada, ni asteriscos.** Es
normal, escríbela completa y da Enter.

**Verificación:** el texto antes del cursor cambia a algo como
`usuario@servidor:~$`. A partir de aquí estás escribiendo en el VPS.

---

## Paso 2 — Revisar que el puerto esté libre 🐧

Este servidor ya tiene otro proyecto usando los puertos 80 y 443, por eso el
backend se publica en el **8080**. Confirma que ese puerto sí esté libre:

```bash
sudo ss -lntp | grep ':8080 '
```

**Dos resultados posibles:**

- **No imprime nada.** El puerto está libre. Continúa al paso 3.
- **Imprime una línea.** Está ocupado. Al final del paso 5 se explica cómo
  cambiar el número.

Confirma también que Docker responde:

```bash
docker ps
```

Debe mostrar una tabla, aunque esté vacía. Si dice "permission denied", antepón
`sudo` a todos los comandos de docker de esta guía.

---

## Paso 3 — Subir el código al VPS

### 3.1 Publicar en GitHub 🪟

El repositorio con README es un entregable de la actividad, así que esto sirve
para dos cosas a la vez.

Crea un repositorio vacío en <https://github.com/new>. No marques ninguna casilla
de inicialización. Luego, en PowerShell, dentro de la carpeta del proyecto:

```powershell
cd C:\ruta\donde\tengas\ProyectoDeCarrera
git init
git add .
git commit -m "Prueba de concepto: firmware, backend y despliegue"
git branch -M main
git remote add origin https://github.com/TU_USUARIO/ProyectoDeCarrera.git
git push -u origin main
```

Si `git` no existe, instálalo desde <https://git-scm.com/download/win> y vuelve a
abrir PowerShell.

### 3.2 Clonar en el VPS 🐧

```bash
cd ~
git clone https://github.com/TU_USUARIO/ProyectoDeCarrera.git
cd ProyectoDeCarrera/deploy
```

**Verificación:**

```bash
ls
```

Debe listar `docker-compose.yml`, `.env.example` y `Caddyfile`, este último sin uso por ahora.

---

## Paso 4 — Configurar y levantar 🐧

Sigues dentro de `~/ProyectoDeCarrera/deploy`.

```bash
cp .env.example .env
nano .env
```

Se abre un editor de texto. Cambia dos valores:

- `POSTGRES_PASSWORD` — pon una contraseña propia, sin espacios ni comillas
- `DEVICE_TOKEN` — invéntate uno, por ejemplo `alarma-uabc-2026`

Para guardar en nano: `Ctrl+O`, Enter, y luego `Ctrl+X` para salir.

Apunta el `DEVICE_TOKEN` que pusiste, lo escribirás en el firmware con el comando `token`.

Ahora levanta todo:

```bash
docker compose up -d --build
```

La primera vez tarda entre 2 y 4 minutos porque descarga las imágenes y construye
el backend.

**Verificación:**

```bash
docker compose ps
```

Los dos servicios (`alarma_db` y `alarma_backend`) deben aparecer como `running`
o `Up`. Si alguno dice `Exited` o `Restarting`, revisa los registros del paso 5.

---

## Paso 5 — Comprobar que responde

### 5.1 Desde el propio VPS 🐧

```bash
curl http://localhost:8080/salud
```

Debe responder un JSON con `"estado":"ok"` y `"base_de_datos":"conectada"`.

Si no responde, revisa los registros:

```bash
docker compose logs backend --tail 30
docker compose logs db --tail 30
```

> **Nota sobre el puerto y HTTPS.** En este servidor los puertos 80 y 443 están
> ocupados por otro proyecto, por lo que el backend se publica en el **8080** por
> HTTP. Let's Encrypt valida los dominios a través del puerto 80, así que no es
> posible emitir un certificado mientras ese puerto esté en uso. El acceso sigue
> protegido por el token del dispositivo y la actividad no exige cifrado en esta
> etapa. Por eso las URL de aquí en adelante usan `http://` y el puerto `:8080`.

### 5.2 Desde Windows 🪟

Abre **otra** ventana de PowerShell, sin cerrar la del SSH.

> **Importante:** en PowerShell, `curl` no es el curl real, es un alias de otro
> comando y se comporta distinto. Escribe siempre **`curl.exe`** con la extensión.

```powershell
curl.exe http://privadaochil.ddns.net:8080/salud
```

Debe responder el mismo JSON, ahora desde fuera del servidor. Si funciona, el
backend ya es alcanzable por Internet.

**Toma captura de pantalla de esta respuesta.** Es la evidencia del backend
desplegado que pide la actividad.

### 5.3 Probar un dato válido y uno incorrecto 🐧

> **Estos dos comandos se ejecutan en la ventana del SSH, no en PowerShell.**
> PowerShell destroza las comillas dentro del JSON antes de que curl las reciba,
> y el resultado es un error de llaves sin cerrar. En Linux las comillas simples
> protegen el contenido tal cual, así que es mucho más simple hacerlo aquí. La
> evidencia vale igual: lo que se está probando es el backend, no el sistema
> operativo desde el que se le llama.

Cambia `TU_TOKEN` por el que pusiste en el `.env`.

Dato válido, debe responder **201**:

```bash
curl -s -w "\n--> HTTP %{http_code}\n" -X POST http://localhost:8080/mediciones \
  -H "Content-Type: application/json" \
  -H "X-Device-Token: TU_TOKEN" \
  -d '{"vivienda_id":"casa-001","zona":"entrada","nodo_id":"nodo-01","sensor_id":"sensor-puerta-01","variable":"estado_puerta","valor":1,"unidad":"estado","numero_registro":1}'
```

Dato incorrecto, debe responder **400** y enumerar los errores:

```bash
curl -s -w "\n--> HTTP %{http_code}\n" -X POST http://localhost:8080/mediciones \
  -H "Content-Type: application/json" \
  -H "X-Device-Token: TU_TOKEN" \
  -d '{"vivienda_id":"casa-001","nodo_id":"nodo-01","variable":"estado_puerta","valor":"abierto"}'
```

Guarda ambas salidas. Son la evidencia de la prueba de dato incorrecto.

#### Si de todos modos lo quieres correr desde Windows

Hay que anteponer `--%`, que le indica a PowerShell que deje de interpretar el
resto de la línea y lo pase tal cual al programa. Sin ese símbolo, las comillas
del JSON se pierden.

```powershell
curl.exe --% -X POST http://privadaochil.ddns.net:8080/mediciones -H "Content-Type: application/json" -H "X-Device-Token: TU_TOKEN" -d "{\"vivienda_id\":\"casa-001\",\"zona\":\"entrada\",\"nodo_id\":\"nodo-01\",\"sensor_id\":\"sensor-puerta-01\",\"variable\":\"estado_puerta\",\"valor\":1,\"unidad\":\"estado\",\"numero_registro\":1}"
```

### Si el puerto 8080 también estuviera ocupado

El contenedor `alarma_backend` no arrancará y los registros dirán
`port is already allocated`. Para ver qué lo tiene:

```bash
sudo ss -lntp | grep ':8080 '
docker ps --format "table {{.Names}}\t{{.Ports}}"
```

La solución es elegir otro número. Edita el archivo:

```bash
nano docker-compose.yml
```

Busca la línea `- "8080:3000"` y cambia solo el número de la izquierda, por
ejemplo `- "8090:3000"`. Guarda con `Ctrl+O`, Enter, `Ctrl+X`, y levanta de nuevo:

```bash
docker compose up -d
```

Después ajusta ese mismo puerto en `BACKEND_BASE` del firmware.

### Si responde en el VPS pero no desde Windows

El backend funciona pero el puerto está cerrado hacia fuera. Dos lugares que
revisar:

```bash
sudo ufw status
```

Si aparece `Status: active`, abre el puerto:

```bash
sudo ufw allow 8080/tcp
```

Si tu proveedor de VPS tiene además un firewall propio en su panel web, abre ahí
el puerto 8080 también.

---

## Paso 6 — Cargar el firmware 🪟

### 6.1 Preparar el Arduino IDE

1. Instala el Arduino IDE desde <https://www.arduino.cc/en/software>
2. **Archivo → Preferencias**. En *Gestor de URLs adicionales de tarjetas* pega:

```
https://raw.githubusercontent.com/espressif/arduino-esp32/gh-pages/package_esp32_index.json
```

3. **Herramientas → Placa → Gestor de tarjetas**. Busca `esp32`, instala el de
   Espressif. Tarda varios minutos.
4. **Herramientas → Gestionar librerías**. Busca `ArduinoJson` e instala la
   **versión 7**. Con la 6 no compila.

### 6.2 Configurar

El firmware ya no lleva la red ni el token escritos: se configuran por comandos
y quedan guardados en la memoria de la placa. Carga `firmware\nodo_sensor\nodo_sensor.ino`,
abre el **Monitor Serie** (115200 baudios, "Nueva línea" abajo) y escribe, uno por uno:

```
wifi nombre de tu red wifi
clave password de tu wifi
token TU_TOKEN
servidor http://privadaochil.ddns.net:8080
```

El `token` es el que generas en la app (Ajustes → Vivienda → Administrar →
Dispositivos) y el `servidor` va **sin diagonal al final**. Con `ver` revisas lo
guardado (la clave y el token salen ocultos) y con `ayuda` ves todos los comandos.
No hace falta recompilar para cambiar de red o de casa.

> El ESP32 solo se conecta a redes de 2.4 GHz. Si tu router tiene una red separada
> de 5 GHz, usa la de 2.4.

### 6.3 Conectar el botón

| ESP32 | Componente |
|---|---|
| GPIO 4 | una pata del push button |
| GND | la otra pata del push button |

No hace falta resistencia: el firmware activa la interna del microcontrolador.
El LED ya está integrado en la placa, no se cablea.

### 6.4 Cargar

1. Conecta el ESP32 por USB
2. **Herramientas → Placa → ESP32 Arduino → ESP32 Dev Module**
3. **Herramientas → Puerto**, elige el COM que aparezca
4. Botón de subir (la flecha)

**Verificación.** Abre **Herramientas → Monitor Serie** y pon **115200 baudios**
en la esquina. Debe verse la conexión Wi-Fi y su IP. Al presionar el botón:

```
[Evento] registro=1 estado=ABIERTA
[POST /mediciones] registro=1 valor=1 codigo=201 latencia=245 ms
```

Si el código es **201**, la cadena completa funciona de punta a punta.

---

## Paso 7 — Ejecutar las pruebas 🪟

1. **Diez transmisiones.** Presiona y suelta el botón diez veces, esperando unos
   segundos entre cada una. Del monitor serie anota para cada una: número de
   registro, código HTTP y latencia. Copia toda la salida a un archivo de texto.

2. **Dato incorrecto.** Ya lo hiciste en el paso 5.3, guarda esa salida.

3. **Pérdida de conexión.** Apaga el Wi-Fi del router. Presiona el botón tres
   veces. El monitor debe mostrar que los eventos van al buffer local. Vuelve a
   encender el Wi-Fi y verifica que se sincronizan solos.

4. **Conteo final.** Confirma que hay diez registros o más:

```powershell
curl.exe "http://privadaochil.ddns.net:8080/mediciones?vivienda_id=casa-001"
```

5. **Video.** Graba de 30 a 60 segundos mostrando: el botón presionándose, el
   monitor serie con el 201, y la consulta devolviendo el dato.

Mándame la salida del monitor serie y lleno las tablas del documento con tus
números reales.

---

---

## Conexión de los sensores definitivos

Reemplazan al push button provisional. Ambos son entradas digitales directas,
sin resistencias externas.

### Contacto magnético MC-38 (puerta o ventana)

| ESP32 | MC-38 |
|---|---|
| GPIO 4 | un cable (cualquiera de los dos) |
| GND | el otro cable |

El MC-38 es un contacto seco sin polaridad, así que no importa cuál cable va a
cada lado. El firmware activa la resistencia de elevación interna.

La parte con cable se atornilla al marco y el imán a la puerta, separados por
menos de 1 cm cuando está cerrada. Al abrirse el imán se aleja, el contacto se
abre y el ESP32 lo lee como apertura.

### Sensor de movimiento AM312

| ESP32 | AM312 |
|---|---|
| 3V3 | VCC |
| GPIO 5 | OUT |
| GND | GND |

(Esto aplica solo si lees el sensor directo en el concentrador con `USAR_SENSORES_LOCALES = true`; en un C3 el AM312 va al GPIO 4.)

El AM312 entrega 3.3 V en su salida, por lo que se conecta directo sin divisor.
No tiene potenciómetros de ajuste como el HC-SR501: su retardo es fijo de unos
2 segundos y su sensibilidad no se modifica. Por eso el firmware agrega un
bloqueo de 8 segundos entre eventos de movimiento, para no llenar el historial
mientras alguien permanece en la habitación.

Al encenderlo tarda entre 30 y 60 segundos en estabilizarse. Durante ese lapso
puede reportar movimiento sin causa real. Espera ese tiempo antes de medir
falsos positivos.

### Separar los sensores en un ESP32-C3 (ESP-NOW)

Arquitectura: cada ESP32-C3 lee **un** sensor (MC-38 o AM312) y manda cada evento por
ESP-NOW al ESP32 concentrador, que sigue siendo el único conectado al Wi-Fi y al
backend y el que decide la alarma.

```
[MC-38 o AM312] -> ESP32-C3 --ESP-NOW (cifrado)--> ESP32 concentrador --Wi-Fi--> backend
```

**Conexiones del C3** (pin editable en `firmware/nodo_c3/nodo_c3.ino`):

| Sensor | Pin del sensor | Pin del ESP32-C3 |
|---|---|---|
| MC-38 (puerta o ventana) | un cable | GPIO 4 |
| MC-38 (puerta o ventana) | otro cable | GND |
| AM312 | VCC | 3V3 (o 5V) |
| AM312 | OUT | GPIO 4 |
| AM312 | GND | GND |

Los dos sensores comparten el GPIO 4, por eso cada C3 lleva uno solo. En el sketch
se elige con `USA_CONTACTOS` (puerta o ventana, valor por defecto) o `USA_PIR`
(movimiento): activa uno y apaga el otro. En el C3 evita los GPIO 2, 8 y 9 (arranque)
y el 18 y 19 (USB).

#### Puesta en marcha (sin teclear nada en los C3)

1. Carga `firmware/nodo_sensor/nodo_sensor.ino` en el concentrador y configúralo por comandos (paso 6.2: `wifi`, `clave`, `token`, `servidor`).
2. Carga `firmware/nodo_c3/nodo_c3.ino` en cada C3 (placa *ESP32C3 Dev Module*, con *USB CDC On Boot* activado si quieres ver el monitor serie). No hay nada que editar: no lleva MAC, red ni llave.
3. **Reinicia el concentrador sin nodos emparejados.** Al arrancar abre solo la ventana de emparejar durante **10 minutos** y el LED de la placa (GPIO 2) parpadea rápido mientras esté abierta.
4. **Enciende los C3** (basta con darles corriente). Cada uno pide la llave de cifrado al concentrador, la guarda, se reinicia y se empareja solo. En el monitor del concentrador verás `[Emparejar] Llave entregada al C3 ...` y luego `[Emparejar] Nodo enlazado: c3-xxxxxx`.
5. Espera 45 s a que el PIR se estabilice (si es un C3 con movimiento). El concentrador mostrará `[ESP-NOW] evento de c3-xxxxxx: ...` con cada apertura o movimiento. Los sensores y nodos aparecen solos en la aplicación.

Después de eso, **conectar corriente es todo**: un C3 ya configurado se reconecta solo al concentrador, aunque cambie el canal del router o el concentrador tarde en encender.

**Agregar otro C3 después.** El concentrador ya tiene nodos, así que no abre la ventana por sí solo. Mantén presionado el botón **BOOT** del concentrador **3 segundos** (o escribe `emparejar` en su monitor): el LED parpadea 2 minutos. Enciende el C3 nuevo en ese lapso.

**Cambios de planes.**

| Quiero | Hago |
|---|---|
| Llevar un C3 a otro concentrador | En el C3: `fabrica` (borra concentrador y llave y reinicia). Luego abre la ventana en el otro concentrador. |
| Borrar todos los C3 del concentrador | `olvidarnodos` en el concentrador. |
| Ver quién está emparejado | `nodos` en el concentrador, `ver` en el C3. |
| Cambiar la llave de todo el sistema | `llave nueva` en el concentrador, `olvidarnodos`, y `fabrica` en cada C3. |

**Comportamiento del C3 sin concentrador.** Busca despierto durante 3 minutos (para que se pueda usar el monitor serie) y después duerme entre intentos, cada vez más espaciados hasta 20 s. Para usar sus comandos pasados esos 3 minutos, reinícialo. Con un concentrador guardado duerme siempre y la búsqueda se va espaciando hasta 60 s; tras 3 envíos fallidos seguidos vuelve a rastrear los 13 canales.

**Si el C3 no se empareja.** Revisa en este orden: que el concentrador tenga la ventana abierta (LED parpadeando o `ver` muestra `Emparejar: abierta`), que esté a pocos metros, y que el monitor del C3 muestre `[Llave] Sin llave: se pide al concentrador`. Si el C3 dice `Este firmware no trae ECDH`, tu versión del core de ESP32 no incluye esa parte de mbedtls: copia la llave a mano (ver abajo).

#### Cifrado

El tráfico ESP-NOW va cifrado (AES-CCM) y cada evento lleva una firma y un número de secuencia, de modo que un paquete falsificado o repetido se descarta. Todas las claves salen de una **llave maestra de 16 bytes** que el concentrador genera al azar la primera vez que arranca. No hay claves escritas en el código.

La llave llega al C3 por radio durante la ventana de emparejar: el C3 y el concentrador generan un par de claves efímeras (ECDH P-256), derivan un secreto común y el concentrador manda la llave cifrada y con etiqueta de autenticación. Quien escuche el aire no puede leerla ni alterarla sin que el C3 la rechace.

**Limitación honesta.** El primer emparejamiento confía en quien conteste primero (confianza en el primer uso). Un atacante presente justo mientras tienes la ventana abierta, y que además se adelante al concentrador real, podría entregarle al C3 una llave suya. Por eso la ventana solo está abierta cuando tú la abres (o los primeros 10 min con cero nodos) y se cierra sola. Una vez emparejado, ya no hay forma de suplantar al concentrador sin la llave. Para producción se cambiaría por un código impreso o un QR en cada nodo.

**Llave a mano (alternativa).** Si prefieres no usar la entrega automática (`RECIBIR_LLAVE_AUTOMATICA = false` en el C3 y `ENTREGAR_LLAVE_AUTOMATICA = false` en el concentrador), muestra la llave con `llave mostrar` en el concentrador y escríbela en el C3 con `llave <32 dígitos hexadecimales>`. Con la llave puesta, el emparejamiento sigue siendo con ventana abierta como arriba. Trátala como una contraseña: no la subas al repositorio.

**Límite:** 6 nodos C3 por concentrador.

**Más contactos en un mismo C3.** Hasta 6 contactos MC-38 por C3 (no con el PIR): añade pines a `PINES_CONTACTOS` en `nodo_c3.ino`. El concentrador admite hasta 8 sensores remotos en total. Con los mismos `sensorId` la aplicación conserva los nombres y el historial. Si quieres que el concentrador también lea sensores propios, pon `USAR_SENSORES_LOCALES = true`.

### HTTPS en el hub y la cámara (opcional)

Por defecto el firmware del hub usa HTTPS (`https://sentinelhome.ddns.net`). Si tu dominio es otro, o para una prueba local sin TLS (`http://IP:PUERTO`), cambia la URL por comando, en el hub y en la cámara. Cómo comprobar el cifrado: `pruebas/HTTPS.md`.

1. Escribe `servidor https://TU_DOMINIO` (sin puerto alterno; el 443 lo atiende Caddy con certificado Let's Encrypt). El firmware usa HTTPS cuando la URL empieza con `https://`.
2. El firmware valida el certificado contra la raíz **ISRG Root X1** (y X2) incluida en `raiz_tls.h`. Si Let's Encrypt cambiara su cadena y el hub imprime errores de certificado, sustituye la raíz en ese archivo.
3. El ESP32 no tiene reloj propio: necesita sincronizar la hora por NTP antes de validar el certificado (lo hace solo al conectarse al Wi-Fi; no envía nada hasta tener hora).
4. Costo: el primer enlace tarda de 1 a 3 s y la conexión se reutiliza después. Si en las pruebas de latencia (`medir_tiempos.js`) el aviso se retrasa de forma apreciable, compara con HTTP en el puerto 8080 y documenta ambos resultados.
5. `HTTPS_VERIFICAR = false` (constante en el código) cifra sin validar el certificado; úsalo solo para diagnosticar.

### Notificación con foto

Cuando la casa está armada y suena la alarma, el servidor manda el aviso de inmediato y, en cuanto la cámara sube la primera foto, un segundo aviso "ALARMA: foto de la cámara" con la imagen. La imagen va en una URL firmada que caduca a los 15 minutos, para que el teléfono pueda descargarla sin enviar la sesión. Android y escritorio muestran la foto dentro de la notificación; iPhone la ignora (al tocar la notificación se abre la app y ahí está en el historial de fotos).

### Historial desplegable

La pantalla principal muestra solo los 5 eventos más recientes. "Ver todo el historial (N)" despliega el resto y "Mostrar menos" lo vuelve a recoger; la app recuerda la última elección en ese navegador.

### Salida audible

Por ahora el GPIO 2 mueve el LED integrado. Para la bocina de 12 V hace falta el
relevador o el transistor que todavía no se adquiere, más su fuente
independiente. **No conectes la bocina directamente a un GPIO.**

Cuando tengas el relevador:

| ESP32 | Relevador |
|---|---|
| GPIO 2 | IN |
| 5V o VIN | VCC |
| GND | GND |

La bocina se alimenta de la fuente de 12 V, pasando por los contactos del
relevador. El ESP32 solo abre y cierra, nunca conduce los 12 V.

---

## Usar la aplicación

La aplicación se sirve desde el mismo backend. Abre en cualquier teléfono:

```
http://privadaochil.ddns.net:8080/
```

No requiere instalación. Para que quede con ícono propio y a pantalla completa,
en Android usa el menú del navegador y elige agregar a pantalla de inicio. En
iPhone usa el botón de compartir de Safari y elige añadir a la pantalla de
inicio.

Para ver otra vivienda, agrega el parámetro al final:

```
http://privadaochil.ddns.net:8080/?vivienda=casa-002
```

La vivienda se crea sola la primera vez que se consulta, sin ningún alta previa.

### Actualizar el despliegue tras estos cambios

```bash
cd ~/ProyectoDeCarrera
git pull
cd deploy
docker compose up -d --build
```

Las tablas nuevas se crean solas al arrancar. Los eventos que ya tenías se
conservan.

## Problemas comunes

| Síntoma | Causa | Solución |
|---|---|---|
| `curl` en PowerShell da error raro | `curl` es alias de otro comando | Usa `curl.exe` con extensión |
| `unmatched close brace/bracket` | PowerShell se comió las comillas del JSON | Haz el POST desde el SSH, o antepón `--%` a los argumentos |
| Responde una página HTML de 404 | La URL apunta a otro servicio | Revisa que sea `http://` y que lleve `:8080`. Con `https://` la petición va al puerto 443, donde está tu otro proyecto |
| PowerShell muestra `>>` y no ejecuta | La línea quedó incompleta por las comillas | `Ctrl+C` para salir, y vuelve a intentar |
| No compila, error en `JsonDocument` | ArduinoJson versión 6 | Instala la versión 7 |
| `codigo=-1` en el monitor | URL con diagonal final, o el certificado aún no se emite | Quita la diagonal, espera un minuto |
| `codigo=401` | El token guardado en la placa no coincide con el del servidor | Escribe `ver` para ver el inicio del token y, si hace falta, `token hv_...` de nuevo |
| `codigo=404` | `BACKEND_BASE` mal escrito | Revisa que sea exactamente el dominio |
| El ESP32 no aparece en Puerto | Falta driver USB, o el cable es solo de carga | Instala driver CP2102 o CH340, prueba otro cable |
| No conecta al Wi-Fi | Red de 5 GHz | Usa la red de 2.4 GHz |
| `port is already allocated` al levantar | El puerto 8080 está ocupado | Cambiarlo, ver el final del paso 5 |
| Responde en el VPS pero no desde Windows | Firewall cerrado | `sudo ufw allow 8080/tcp`, y revisar el panel del proveedor |
| `alarma_backend` reiniciándose | Contraseña de Postgres con caracteres raros | Usa solo letras y números en `.env` |

### Comandos útiles en el VPS 🐧

```bash
cd ~/ProyectoDeCarrera/deploy

docker compose ps                    # estado de los servicios
docker compose logs -f backend       # ver registros en vivo (Ctrl+C para salir)
docker compose restart backend       # reiniciar solo el backend
docker compose down                  # detener todo
docker compose up -d --build         # levantar de nuevo tras cambiar código
```

Para actualizar el código después de un cambio:

```bash
cd ~/ProyectoDeCarrera
git pull
cd deploy
docker compose up -d --build
```
