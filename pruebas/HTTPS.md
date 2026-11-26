# HTTPS dispositivo → backend: qué se hizo y cómo demostrarlo

## Qué cambió
- El firmware del hub trae **HTTPS por omisión** (`https://sentinelhome.ddns.net`). Antes traía HTTP en el puerto 8080.
- El hub valida el certificado del servidor contra la raíz ISRG (Let's Encrypt) guardada en `raiz_tls.h`. No se usa
  `setInsecure()`: si el certificado no es válido, no envía.
- La hora por NTP se sincroniza siempre (hace falta para validar el certificado y para fechar los eventos). Mientras no
  hay hora, el hub no envía y guarda los eventos en la cola de flash.
- `docker-compose.yml` publica el puerto 8080 **solo en 127.0.0.1**: desde Internet el backend solo se alcanza por
  HTTPS a través del proxy. (`BACKEND_BIND=0.0.0.0` en `.env` lo reabre; solo para pruebas locales.)
- El backend manda `Strict-Transport-Security` cuando la petición llegó por HTTPS.
- Un paquete ESP-NOW del nodo al hub viaja cifrado y firmado; el hub lo reenvía al backend por HTTPS.

## Evidencia (dos minutos)
Desde cualquier computadora con `openssl` y `curl`:

    ./pruebas/verificar_https.sh sentinelhome.ddns.net | tee evidencia_https.txt

Comprueba: certificado y cadena válidos, protocolo TLS 1.2/1.3, `GET /salud` por HTTPS con HSTS, `POST /mediciones`
sin token rechazado (401) y que el puerto 8080 en HTTP plano ya no sirve la API. Complementos para el anexo:
captura del candado del navegador en `https://sentinelhome.ddns.net/salud` y el Monitor Serie del hub mostrando
`[POST] ... codigo=201` con la URL `https://...` en el comando `ver`.

## Si el dominio real es otro
El dominio de este repositorio aparece de dos maneras en documentos antiguos (`privadaochil.ddns.net` y
`sentinelhome.ddns.net`). El firmware y los scripts usan `sentinelhome.ddns.net`. Si el que está en producción es
otro, se cambia con el comando `servidor https://TU_DOMINIO` en el hub o editando `BACKEND_POR_DEFECTO`.
