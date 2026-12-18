// Pausa de peticiones al servidor cuando el Wi-Fi esta arriba pero no hay Internet.
// Sin ella, cada peticion bloquea el ciclo principal hasta su limite de tiempo y la sirena llega tarde.
// El reloj se pasa como parametro para probarlo en PC (ver firmware/pruebas_host).
#pragma once
#include <stdint.h>

struct PausaRed {
  uint32_t hasta = 0;
  bool activa = false;

  void iniciar(uint32_t ahora, uint32_t duracionMs) { hasta = ahora + duracionMs; activa = true; }
  void limpiar() { activa = false; }

  // millis() se desborda cada ~49 dias: la resta con signo lo resuelve
  bool enPausa(uint32_t ahora) {
    if (!activa) return false;
    if ((int32_t)(hasta - ahora) > 0) return true;
    activa = false;
    return false;
  }
};

// codigo <= 0: no hubo respuesta (sin conexion, tiempo agotado). Cualquier codigo HTTP, aunque sea 401 o 500, significa que el servidor contesto.
inline bool fallaDeRed(int codigoHttp) { return codigoHttp <= 0; }
