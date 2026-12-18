# Pruebas con el hardware

Orden pensado para que, si algo falla, se sepa en qué eslabon esta el problema.
Antes de tocar placas, el servidor se puede probar solo con `simular.js`.

## 0. Servidor (sin hardware)

1. Despliega: `cd deploy && ./desplegar_vps.sh` (respalda, actualiza con los dos compose y verifica el acceso publico).
2. Abre la pagina y crea tu cuenta. engranaje > Vivienda > Administrar > "Generar token nuevo" y guarda el `hv_...`.
3. Prueba con el simulador (desde cualquier computadora con Node 18+):
   ```
   node pruebas/simular.js --url https://sentinelhome.ddns.net --token hv_XXXX registro
   ```
   Deben aparecer 3 sensores con la etiqueta "Nuevo". Si no: token o URL incorrectos.
4. Arma la casa en la app y corre `... alarma`. Debe llegar el push. En el log del servidor
   (`docker logs -f alarma_backend`) aparecen las lineas de medicion de entrega (ver 4).
5. Con `... camara` abierto en otra terminal, repite `alarma` (con la alarma apagada antes):
   debe tomar 3 fotos y verse la galeria en la app.

## 1. Hub (nodo_sensor.ino)

- Configura por el Monitor Serie: `wifi`, `clave`, `token hv_...` y `servidor https://sentinelhome.ddns.net` (por omisión ya es HTTPS; solo en una prueba local sin TLS se usa `http://IP:PUERTO`). Todo queda guardado en flash.
- Serial a 115200. Esperado: `[WiFi] Conectado`, `[ESP-NOW] Escuchando`, y cada ~30 s el latido con `codigo=200`.
- `codigo=401` o `403` = token incorrecto. `codigo=-1` = sin ruta al servidor (URL o puerto).
- En la app, el banner "El concentrador no se comunica" debe desaparecer.
- Buzzer en GPIO 4: "Probar la sirena" en el engranaje de ajustes debe hacerlo sonar (y encender el LED de GPIO 2).
- Sirena continua: abre un contacto armado y escucha 10 s; no debe cortarse ni siquiera mientras el monitor imprime `[Alarma] Aviso al backend`. Anota los tiempos `[Tiempo]` y `latencia=`.
  Si solo se oye un "clic", es un buzzer pasivo.

## 2. Nodo C3 (nodo_c3.ino)

- No hay MAC ni llave que copiar: el C3 se empareja solo con la ventana abierta del hub (`emparejar` o BOOT 3 s; ver PASOS.md, paso 9).
- Serial del C3: debe mostrar que encontro al concentrador y en que canal. Sin eso no hay comunicacion.
- Al encender debe aparecer en la app, en ~30 s, el nodo `c3-xxxxxx` con sus sensores "Nuevo"
  (el PIR despues de 45 s de estabilizacion).
- Abre y cierra el contacto: el estado cambia en la app en ~1 s (la pagina consulta cada segundo). Con la casa armada suena la sirena.
- Apaga el C3 y espera ~2 min: debe llegar el aviso "Un nodo dejo de responder".
- Apaga el hub y espera ~3 min: debe llegar "Concentrador sin conexion".

## 3. Camara (MC210 por el puente WireGuard)

- Primero el tunel: `bash firmware/puente_camara_s3/vps/verificar_puente.sh` (ver `backend/onvif/README.md`).
- En la app: "Tomar foto" -> la foto aparece en la galeria en pocos segundos.
- "Ver en vivo" -> video unos segundos; se corta solo a los 5 min o sin espectadores.
- Alarma real: la camara toma 3 fotos sola. La alarma debe sonar aunque la camara este desconectada.

## 4. Notificaciones lentas: como leer el log

`docker logs -f alarma_backend` muestra, por cada alarma, tres lineas:

```
Alarma recibida: el concentrador tardo A ms en avisar desde que detecto el evento.
Push ID enviado a N de N dispositivo(s); el servicio de push lo acepto en B ms.
Push ID recibido en un telefono C ms despues de salir del servidor (1/N).
```

- **A grande** (> 1000 ms): la demora esta en el hub o su Wi-Fi (reintentos, red lenta).
- **B grande**: el servicio de Apple/Google tarda en aceptar el aviso (red del VPS hacia ellos).
- **C grande** con B pequeno: el aviso llego a Apple/Google rapido pero el telefono lo entrega tarde.
  Casi siempre es ahorro de bateria del telefono o del navegador: quita la restriccion de bateria a la
  app instalada (Android) o revisa que la PWA este instalada en la pantalla de inicio (iPhone).
- **Falta la linea C**: el telefono nunca confirmo; el aviso no llego o el service worker no se actualizo
  (cierra y reabre la app una vez tras actualizar).

## 5. Pruebas de las funciones opcionales

- **Modales:** el engranaje abre los ajustes; "Ver galeria" muestra las fotos y, en la otra pestana, los eventos de la camara; la franja "Historial" abre la linea de tiempo completa. Escape o la X los cierra, y tocar una foto la abre encima de la galeria.
- **Notificacion con foto:** con la casa armada y la camara encendida, abre una puerta. Deben llegar dos avisos: el de alarma (rapido) y, unos segundos despues, "ALARMA: foto de la camara" con la imagen (Android/escritorio). La URL de la foto sin firma devuelve 401; con firma expirada tambien.
- **HTTPS:** viene activo por omision; el Serial debe mostrar la hora sincronizada (`ver`) y los envios con codigo 200. Si sale error de certificado, revisa la hora (NTP) y `raiz_tls.h`. Ver `pruebas/HTTPS.md`.
- **Cifrado ESP-NOW:** siempre activo. Prueba negativa: `olvidarnodos` en el hub; los eventos del C3 dejan de aceptarse hasta volver a emparejarlo.
- **Cola offline del C3:** apaga el hub, abre y cierra el contacto varias veces y enciende el hub; los eventos (hasta 64 por C3) deben llegar en menos de un minuto. Si el C3 se reinicia en medio, se pierden: la cola esta en RAM.
- **Internet caido con Wi-Fi:** quita solo la salida a Internet del router; la sirena debe sonar de inmediato y `ver` en el hub muestra la cola en flash.
