// Cola de eventos en flash (LittleFS): sobrevive a reinicios y cortes de luz
//cada evento se escribe antes de enviarse y se borra solo cuando el servidor confirma
// registros de 96 bytes con CRC16 en /cola.bin; un cursor (NVS) marca el primer pendiente
//Entrega al menos una vez + servidor idempotente (uid_evento) = una sola vez efectiva
// Para probarla en PC se compila con -DCOLA_PRUEBA_HOST (ver firmware/pruebas_host)
#pragma once
#include <stdint.h>
#include <string.h>

#ifndef COLA_PRUEBA_HOST
#include <LittleFS.h>
#include <Preferences.h>
#endif

const uint16_t COLA_MAGIA = 0xC01A;
const uint32_t COLA_MAX_REGISTROS = 4000;
const uint8_t  COLA_BANDERA_DISPARO = 1;

//un evento pendiente, de tamano fijo
struct __attribute__((packed)) RegistroCola {
  uint16_t magia;
  uint8_t  version;
  uint8_t  banderas;
  uint32_t arranque;
  uint32_t numero;
  uint32_t tsUnix;
  uint32_t ms;
  int16_t  valor;
  char     variable[16];
  char     zona[16];
  char     sensorId[24];
  char     nodoId[16];
  uint16_t crc;
};
static_assert(sizeof(RegistroCola) == 96, "RegistroCola debe medir 96 bytes");

// CRC-16 para detectar un registro escrito a medias
inline uint16_t colaCrc16(const uint8_t* d, size_t n) {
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

  //Monta LittleFS y recorta un registro incompleto si hubo corte de luz
  bool iniciar(Preferences* prefs, const char* ruta = "/cola.bin", uint32_t maxRegistros = COLA_MAX_REGISTROS) {
    prefs_ = prefs;
    ruta_ = ruta;
    max_ = maxRegistros;
    listo_ = false;
    if (!LittleFS.begin(true)) return false;
    uint32_t tam = 0;
    if (LittleFS.exists(ruta_)) {
      File f = LittleFS.open(ruta_, "r");
      if (!f) return false;
      tam = (uint32_t)f.size();
      f.close();
    }
    cursor_ = prefs_->getUInt("colaCur", 0);
    total_ = tam / sizeof(RegistroCola);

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

  // Si esta llena: compacta lo ya confirmado y, si aun no cabe, descarta los mas antiguos
  bool agregar(RegistroCola r) {
    if (!listo_) return false;
    if (total_ >= max_) {
      if (cursor_ > 0) {
        if (!copiarDesde(cursor_, total_)) return false;
      }
      if (total_ >= max_) {
        uint32_t quitar = max_ / 4;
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

  //lee el primer pendiente sin quitarlo y salta los danados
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

  // el servidor confirmo: avanza el cursor
  void confirmar() {
    if (!listo_ || cursor_ >= total_) return;
    cursor_++;
    if (cursor_ >= total_) {
      LittleFS.remove(ruta_);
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

  //Reescribe con un archivo temporal y rename: si se va la luz, el original queda intacto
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
