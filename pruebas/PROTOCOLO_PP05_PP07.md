# Protocolo de ejecución: PP-05 y PP-07 (Taller 10, sección 9.4)

Estas dos pruebas se ejecutan **con el hardware** (hub, nodo C3, router, servidor desplegado). Este documento fija
cómo hacerlas y dónde anotar lo que se mida. **Las tablas de resultados están vacías a propósito: se llenan solo con
lo observado en la ejecución real.**

Material: hub con el firmware actual (cola en flash), un nodo C3 con contacto magnético, la app abierta en el
teléfono, acceso al router, un cronómetro, y la salida del Monitor Serie del hub (115200) guardada en un archivo.

---

## PP-05 · Reconexión del concentrador (sin pérdida de eventos)

**Qué se demuestra:** con el sistema armado y sin Internet, el evento dispara la sirena de inmediato, se guarda en la
flash y llega al servidor con su hora real cuando vuelve la red; aunque el hub se reinicie en medio, no se pierde
nada y sigue armado.

### Preparación
1. Sistema ARMADO desde la app. En el hub, comando `ver`: debe mostrar `Armado: ARMADO`, `Cola: 0 pendientes (en flash)` y `Hora: sincronizada (NTP)`.
2. Anota la hora de inicio (T0) y arranca la grabación del Monitor Serie.

### Parte A · Corte de red
| # | Acción | Resultado esperado |
|---|---|---|
| A1 | Apagar el router (T0). Esperar 30 s. | El hub sigue vivo; `[POST] ... codigo=-1` o sin red. |
| A2 | Abrir el contacto (T1). Cronometrar hasta que suene la sirena. | La sirena suena sin Internet. En el Serie: `Sin conexion. El evento se conserva en la cola` y `[Cola] Guardado en flash. Pendientes: 1`. |
| A3 | Cerrar el contacto y abrirlo otra vez (T2). | `Pendientes: 2`. |
| A4 | Con el router aún apagado, `ver`. | `Cola: 2 pendientes (en flash)`. |

### Parte B · Reinicio del hub sin red (observación "arranca desarmado")
| # | Acción | Resultado esperado |
|---|---|---|
| B1 | Con el router apagado, reiniciar el hub (botón EN o desconectar y conectar). | Arranca; `[Cola] Hay 2 eventos guardados de antes del reinicio`. |
| B2 | `ver`. | `Armado: ARMADO (ultimo estado conocido)`, `Cola: 2 pendientes`. |
| B3 | Abrir el contacto (T3). | La sirena suena aunque el hub no tuvo Internet desde el reinicio. |

### Parte C · Regreso de la red
| # | Acción | Resultado esperado |
|---|---|---|
| C1 | Encender el router (T4). Esperar el Wi-Fi y la hora (NTP). | `[Cola] Sincronizados: N. Restantes: 0`. |
| C2 | En la app, revisar el historial. | Los eventos de T1, T2 y T3 aparecen con la **hora a la que ocurrieron**, no la de llegada. Llegó el aviso "Alarma ocurrida sin conexión" si la sirena ya había terminado más de 30 s antes. |
| C3 | En la base: `SELECT ocurrido_en, creado_en, origen_tiempo, uid_evento FROM mediciones ORDER BY id DESC LIMIT 10;` | `ocurrido_en` dentro de la ventana del corte; `creado_en` (llegada) posterior; sin `uid_evento` repetidos. |
| C4 | Repetir el envío cortando la red justo al confirmar (opcional). | Si el servidor ya tenía el evento, responde 200 (duplicada): sin filas dobles. |

### Criterio de aprobación
Sirena en A2 y B3; todos los eventos de A2, A3 y B3 presentes en el historial tras C1; horas de ocurrencia correctas; ninguna fila duplicada; cola en 0.

### Resultados (llenar al ejecutar)
| Dato | Valor medido |
|---|---|
| Fecha y hora de la prueba | |
| Versión de firmware (commit) | |
| Tiempo contacto → sirena sin red (A2) | |
| Pendientes antes del reinicio / después (A4, B2) | |
| Estado de armado tras reiniciar sin red (B2) | |
| Sirena tras reiniciar sin red (B3) | |
| Eventos recibidos tras volver la red / esperados | |
| Horas `ocurrido_en` vs hora real anotada (T1, T2, T3) | |
| Duplicados | |
| Resultado | Cumple / No cumple |
| Observaciones y capturas (Serie, app, consulta SQL) | |

---

## PP-07 · Flujo completo con la casa armada

**Qué se demuestra:** de extremo a extremo (contacto → ESP-NOW → hub → HTTPS → backend → app/push/foto), el tiempo
en que el usuario se entera.

### Procedimiento
1. Sistema armado; red normal; app abierta con la sesión iniciada y notificaciones push activas.
2. Abrir el contacto y cronometrar (con video del teléfono y de la sirena, por ejemplo) cuatro marcas: sirena, alarma en la app, push, foto. Repetir **10 veces** y anotar cada una.
3. Medir el tramo servidor con el script (no incluye el tramo inalámbrico):
   `node pruebas/medir_tiempos.js --url https://sentinelhome.ddns.net --token TU_TOKEN --email tu@correo.com --clave "tu clave"`
   Copiar la salida completa.
4. Para comprobar que el cifrado no cambió los tiempos, guardar también `pruebas/verificar_https.sh | tee evidencia_https.txt`.

### Resultados (llenar al ejecutar)
| Repetición | Contacto → sirena (s) | → alarma en la app (s) | → push (s) | → foto (s) |
|---|---|---|---|---|
| 1 | | | | |
| 2 | | | | |
| 3 | | | | |
| 4 | | | | |
| 5 | | | | |
| 6 | | | | |
| 7 | | | | |
| 8 | | | | |
| 9 | | | | |
| 10 | | | | |
| **Mediana / máximo** | | | | |

Criterio de aprobación (propuesto, ajústalo al requisito RNF del Taller 6 que corresponda): se define de antemano el
máximo aceptable para "unos segundos" y se compara con el máximo medido. Resultado: Cumple / No cumple. Salida de
`medir_tiempos.js` anexada como Anexo H.
