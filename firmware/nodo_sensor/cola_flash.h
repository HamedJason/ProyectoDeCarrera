// Cola persistente de eventos en la flash del ESP32 (sistema de archivos LittleFS).
//
// Problema que resuelve (CU-06, operar sin conexion y sincronizar): un buffer en RAM pierde los eventos si el
// concentrador se reinicia (corte de luz, reset) justo cuando no hay Internet, que es cuando mas importa guardarlos.
// Aqui cada evento se escribe en flash ANTES de intentar enviarlo y solo se borra cuando el servidor lo confirma.
//
// Diseno:
//   - Archivo /cola.bin con registros de tamano fijo (96 bytes) agregados al final; cada uno lleva CRC16, asi un
//     registro a medio escribir por un corte de energia se detecta y se salta.
//   - Un cursor (en NVS, clave "colaCur") marca el primer registro aun no confirmado. Confirmar = avanzar el cursor.
//     Si se cae la luz entre enviar y avanzar el cursor, el evento se reenvia; el servidor lo reconoce por su
//     uid_evento y no lo duplica (entrega al-menos-una-vez + servidor idempotente = una sola vez efectiva).
//   - Cuando todo esta confirmado el archivo se vacia. Tope de MAX_REGISTROS (4000 = 384 KB de los ~1.5 MB de la
//     particion): si se llena, primero se compacta (se quitan los ya confirmados) y solo si aun asi no cabe se
//     descartan los mas antiguos, contandolos en perdidos().
//   - Desgaste: LittleFS reparte las escrituras entre todos los bloques. Un bloque de 4 KB aguanta ~100 000 borrados;
//     con ~370 bloques libres y un evento por escritura son del orden de decenas de millones de eventos.
//   - Sin microSD: no hay SPI ni contactos extra, no se corrompe por golpes o vibracion y el modulo no se descompone.
//
// Para probar la logica en una PC (sin ESP32) se compila con -DCOLA_PRUEBA_HOST y una version falsa de LittleFS.

#pragma once
#include <stdint.h>
#include <string.h>

#ifndef COLA_PRUEBA_HOST
#include <LittleFS.h>
#include <Preferences.h>
#endif

const uint16_t COLA_MAGIA = 0xC01A;
const uint32_t COLA_MAX_REGISTROS = 4000;
const uint8_t  COLA_BANDERA_DISPARO = 1;   // este evento hizo sonar la alarma

struct __attribute__((packed)) RegistroCola {
  uint16_t magia;
  uint8_t  version;
  uint8_t  banderas;
  uint32_t arranque;     // identificador (aleatorio) del arranque en que se capturo
  uint32_t numero;       // contador dentro de ese arranque (tambien es numero_registro)
  uint32_t tsUnix;       // hora real al capturar; 0 = aun no habia hora
  uint32_t ms;           // millis() al capturar: permite reconstruir la hora si llega despues por NTP
  int16_t  valor;
  char     variable[16];
  char     zona[16];
  char     sensorId[24];
  char     nodoId[16];
  uint16_t crc;
};
static_assert(sizeof(RegistroCola) == 96, "RegistroCola debe medir 96 bytes");

inline uint16_t colaCrc16(const uint8_t* d, size_t n) {   // CRC-16/CCITT-FALSE
  uint16_t crc = 0xFFFF;
  for (size_t i = 0; i < n; i++) {
    crc ^= (uint16_t)d[i] << 8;
    for (int b = 0; b < 8; b++) crc = (crc & 0x8000) ? (uint16_t)((crc << 1) ^ 0x1021) : (uint16_t)(crc << 1);
  }
  return crc;
}

inline void colaSellar(RegistroCola& r) {
  r.magia = COLA_MAGIA;
  r.version = 1;
  r.crc = colaCrc16((const uint8_t*)&r, sizeof(RegistroCola) - 2);
}

inline bool colaValido(const RegistroCola& r) {
  return r.magia == COLA_MAGIA && r.version == 1 &&
         r.crc == colaCrc16((const uint8_t*)&r, sizeof(RegistroCola) - 2);
}

class ColaFlash {
 public:
  // prefs: la instancia de Preferences ya abierta donde se guarda el cursor.
  bool iniciar(Preferences* prefs, const char* ruta = "/cola.bin", uint32_t maxRegistros = COLA_MAX_REGISTROS) {
    prefs_ = prefs;
    ruta_ = ruta;
    max_ = maxRegistros;
    listo_ = false;
    if (!LittleFS.begin(true)) return false;   // true: formatea si es la primera vez
    uint32_t tam = 0;
    if (LittleFS.exists(ruta_)) {
      File f = LittleFS.open(ruta_, "r");
      if (!f) return false;
      tam = (uint32_t)f.size();
      f.close();
    }
    cursor_ = prefs_->getUInt("colaCur", 0);
    total_ = tam / sizeof(RegistroCola);
    // Un corte de energia pudo dejar un registro a medias al final: se recorta para mantener la alineacion
    if (tam % sizeof(RegistroCola) != 0) {
      if (cursor_ > total_) cursor_ = total_;
      if (!copiarDesde(0, total_)) return false;
    }
    if (cursor_ > total_) cursor_ = total_;
    if (total_ > 0 && cursor_ >= total_) { LittleFS.remove(ruta_); total_ = 0; cursor_ = 0; guardarCursor(); }
    listo_ = true;
    return true;
  }

  bool disponible() const { return listo_; }
  uint32_t pendientes() const { return listo_ ? total_ - cursor_ : 0; }
  uint32_t perdidos() const { return perdidos_; }

  bool agregar(RegistroCola r) {
    if (!listo_) return false;
    if (total_ >= max_) {
      if (cursor_ > 0) {
        if (!copiarDesde(cursor_, total_)) return false;          // quita lo ya confirmado, no se pierde nada
      }
      if (total_ >= max_) {
        uint32_t quitar = max_ / 4;                                 // sigue lleno: se sacrifican los mas antiguos
        if (!copiarDesde(quitar, total_)) return false;
        perdidos_ += quitar;
      }
    }
    colaSellar(r);
    File f = LittleFS.open(ruta_, "a");
    if (!f) return false;
    size_t n = f.write((const uint8_t*)&r, sizeof(r));
    f.close();
    if (n != sizeof(r)) return false;
    total_++;
    return true;
  }

  // Lee el primer evento pendiente sin quitarlo. Los registros danados se saltan.
  bool siguiente(RegistroCola& r) {
    if (!listo_) return false;
    while (cursor_ < total_) {
      File f = LittleFS.open(ruta_, "r");
      if (!f) return false;
      f.seek((uint32_t)cursor_ * sizeof(RegistroCola));
      size_t n = f.read((uint8_t*)&r, sizeof(r));
      f.close();
      if (n == sizeof(r) && colaValido(r)) return true;
      saltarDanado();
    }
    return false;
  }

  // El servidor confirmo el que devolvio siguiente(): se avanza el cursor
  void confirmar() {
    if (!listo_ || cursor_ >= total_) return;
    cursor_++;
    if (cursor_ >= total_) {
      LittleFS.remove(ruta_);   // todo enviado: el archivo vuelve a empezar vacio
      total_ = 0;
      cursor_ = 0;
    }
    guardarCursor();
  }

 private:
  Preferences* prefs_ = nullptr;
  const char* ruta_ = "/cola.bin";
  uint32_t max_ = COLA_MAX_REGISTROS;
  uint32_t total_ = 0;
  uint32_t cursor_ = 0;
  uint32_t perdidos_ = 0;
  bool listo_ = false;

  void guardarCursor() { prefs_->putUInt("colaCur", cursor_); }

  void saltarDanado() {
    cursor_++;
    if (cursor_ >= total_) { LittleFS.remove(ruta_); total_ = 0; cursor_ = 0; }
    guardarCursor();
  }

  // Reescribe el archivo conservando los registros [desde, hasta). Usa un archivo temporal y lo renombra: si se va la
  // luz a medias queda el original intacto.
  bool copiarDesde(uint32_t desde, uint32_t hasta) {
    const char* tmp = "/cola.tmp";
    File o = LittleFS.open(ruta_, "r");
    File d = LittleFS.open(tmp, "w");
    if (!o || !d) { if (o) o.close(); if (d) d.close(); return false; }
    o.seek((uint32_t)desde * sizeof(RegistroCola));
    RegistroCola r;
    uint32_t copiados = 0;
    for (uint32_t i = desde; i < hasta; i++) {
      if (o.read((uint8_t*)&r, sizeof(r)) != sizeof(r)) break;
      if (d.write((const uint8_t*)&r, sizeof(r)) != sizeof(r)) { o.close(); d.close(); LittleFS.remove(tmp); return false; }
      copiados++;
    }
    o.close();
    d.close();
    LittleFS.remove(ruta_);
    if (!LittleFS.rename(tmp, ruta_)) return false;
    uint32_t viejoCursor = cursor_;
    total_ = copiados;
    cursor_ = viejoCursor > desde ? viejoCursor - desde : 0;
    if (cursor_ > total_) cursor_ = total_;
    guardarCursor();
    return true;
  }
};
