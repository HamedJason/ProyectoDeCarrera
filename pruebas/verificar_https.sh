#!/usr/bin/env bash
# Evidencia de que la comunicacion dispositivo -> backend viaja por HTTPS.
# Uso:   ./verificar_https.sh [dominio]          (por omision sentinelhome.ddns.net)
# Variables: PUERTO_HTTPS (443), PUERTO_HTTP_PLANO (8080: el puerto por el que antes se aceptaba HTTP),
#            CA_PRUEBA (archivo .pem de una CA propia, solo para ensayar el script con un certificado local)
# Imprime una linea OK/FALLA por comprobacion y termina con codigo distinto de cero si algo falla.
# Guarda la salida como evidencia:  ./verificar_https.sh | tee evidencia_https_$(date +%F).txt
set -uo pipefail
DOM="${1:-sentinelhome.ddns.net}"
P="${PUERTO_HTTPS:-443}"
PLANO="${PUERTO_HTTP_PLANO:-8080}"
CURL=(curl -sS --max-time 10)
[ -n "${CA_PRUEBA:-}" ] && CURL+=(--cacert "$CA_PRUEBA") && OSSL_CA=(-CAfile "$CA_PRUEBA") || OSSL_CA=()
fallos=0
ok()    { echo "OK     $*"; }
falla() { echo "FALLA  $*"; fallos=$((fallos + 1)); }

echo "Evidencia HTTPS - $DOM:$P - $(date '+%F %T %Z')"
echo

# 1. Handshake TLS y certificado (lo mismo que hace el ESP32: valida la cadena contra una raiz conocida)
SALIDA=$(echo | openssl s_client -connect "$DOM:$P" -servername "$DOM" "${OSSL_CA[@]}" -verify_return_error 2>&1)
if echo "$SALIDA" | grep -q "Verification: OK\|Verify return code: 0"; then ok "Certificado valido y cadena verificada"; else falla "El certificado no se pudo verificar"; fi
echo "$SALIDA" | grep -E "Protocol|Cipher is|New, TLS" | head -3 | sed 's/^/       /'
CERT=$(echo | openssl s_client -connect "$DOM:$P" -servername "$DOM" "${OSSL_CA[@]}" 2>/dev/null | openssl x509 -noout -subject -issuer -dates 2>/dev/null)
echo "$CERT" | sed 's/^/       /'
PROTO=$(echo "$SALIDA" | grep -m1 -oE "TLSv1\.[23]")
case "$PROTO" in TLSv1.2|TLSv1.3) ok "Protocolo $PROTO";; *) falla "Protocolo TLS no aceptable (${PROTO:-ninguno})";; esac

# 2. Peticion real al backend y cabecera HSTS
CAB=$("${CURL[@]}" -D - -o /dev/null "https://$DOM:$P/salud" 2>&1)
if echo "$CAB" | head -1 | grep -q " 200"; then ok "GET /salud por HTTPS responde 200"; else falla "GET /salud por HTTPS no respondio 200: $(echo "$CAB" | head -1)"; fi
if echo "$CAB" | grep -qi "^strict-transport-security:"; then ok "Cabecera Strict-Transport-Security presente"; else falla "Falta la cabecera Strict-Transport-Security"; fi

# 3. El dispositivo sin token no puede escribir (autenticacion), y con HTTPS la peticion llega a ese control
COD=$("${CURL[@]}" -o /dev/null -w "%{http_code}" -X POST -H "Content-Type: application/json" -d '{}' "https://$DOM:$P/mediciones" 2>&1)
case "$COD" in 401|403) ok "POST /mediciones sin token rechazado ($COD)";; *) falla "POST sin token devolvio $COD (se esperaba 401/403)";; esac

# 4. HTTP plano: no debe ofrecer el servicio (puerto $PLANO cerrado o sin respuesta del backend)
COD=$("${CURL[@]}" -o /dev/null -w "%{http_code}" "http://$DOM:$PLANO/salud" 2>/dev/null || true)
case "$COD" in 200) falla "El backend SIGUE respondiendo por HTTP plano en el puerto $PLANO";; *) ok "HTTP plano en el puerto $PLANO no sirve la API (codigo recibido: ${COD:-000}; 000 = sin conexion)";; esac

echo
if [ "$fallos" -eq 0 ]; then echo "RESULTADO: todas las comprobaciones pasaron."; else echo "RESULTADO: $fallos comprobacion(es) fallaron."; exit 1; fi
