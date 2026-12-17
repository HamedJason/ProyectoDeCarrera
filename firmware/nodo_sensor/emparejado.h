// Entrega automatica de la llave maestra al emparejar un C3 con el concentrador.
// El C3 sin llave pide una; el concentrador, solo con su ventana de emparejar abierta, se la manda
// cifrada con un secreto que ambos calculan (ECDH P-256 con claves temporales). Nunca viaja en claro.
// Esta es la unica copia con logica: nodo_c3/ y nodo_sensor/ llevan una copia IDENTICA
// (pruebas_host/correr.sh avisa si dejan de coincidir) y pruebas_host/prueba_emparejado.cpp la prueba en PC.
#pragma once
#include <stdint.h>
#include <string.h>
#include <mbedtls/ecp.h>
#include <mbedtls/ecdh.h>
#include <mbedtls/md.h>
#include <mbedtls/sha256.h>

#if defined(ARDUINO)
#include <Arduino.h>
#else
#include <sys/random.h>
#endif

// Si el core de ESP32 no trae ECDH P-256, se desactiva y la llave se copia a mano (comando llave)
#if defined(MBEDTLS_ECDH_C) && defined(MBEDTLS_ECP_C) && defined(MBEDTLS_ECP_DP_SECP256R1_ENABLED)
#define EMPAREJADO_ECDH 1
#else
#define EMPAREJADO_ECDH 0
#endif

#if EMPAREJADO_ECDH

const uint8_t TIPO_PIDE_LLAVE    = 7;
const uint8_t TIPO_ENTREGA_LLAVE = 8;

// 107 bytes; distinto del paquete de sensor (89), asi se distinguen por el tamano
struct __attribute__((packed)) PaqueteLlave {
  uint8_t magia[2];     // 'S','L'
  uint8_t version;      // 1
  uint8_t tipo;         // TIPO_PIDE_LLAVE o TIPO_ENTREGA_LLAVE
  uint8_t macNodo[6];   // MAC del C3 que la pide
  uint8_t pub[65];      // clave publica temporal de quien envia
  uint8_t cifrada[16];  // solo en la entrega: llave maestra cifrada
  uint8_t tag[16];      // solo en la entrega: firma de todo lo anterior
};
static_assert(sizeof(PaqueteLlave) == 107, "PaqueteLlave debe medir 107 bytes");

// Claves temporales: se generan para cada intento y no se guardan en flash
struct ParEfimero {
  uint8_t priv[32];
  uint8_t pub[65];
  bool listo;
  ParEfimero() : listo(false) { memset(priv, 0, sizeof(priv)); memset(pub, 0, sizeof(pub)); }
};

inline int empRng(void*, unsigned char* salida, size_t n) {
#if defined(ARDUINO)
  esp_fill_random(salida, n);
#else
  size_t hecho = 0;
  while (hecho < n) {
    ssize_t r = getrandom(salida + hecho, n - hecho, 0);
    if (r <= 0) return -1;
    hecho += (size_t)r;
  }
#endif
  return 0;
}

inline void empBorrar(void* p, size_t n) {
  volatile uint8_t* v = (volatile uint8_t*)p;
  while (n--) *v++ = 0;
}

inline bool empIgual(const uint8_t* a, const uint8_t* b, size_t n) {
  uint8_t d = 0;
  for (size_t i = 0; i < n; i++) d |= (uint8_t)(a[i] ^ b[i]);
  return d == 0;
}

inline void empSha256(const uint8_t* datos, size_t n, uint8_t* salida32) {
  mbedtls_sha256(datos, n, salida32, 0);
}

inline bool empGenerarPar(ParEfimero& par) {
  mbedtls_ecp_group g;
  mbedtls_mpi d;
  mbedtls_ecp_point Q;
  mbedtls_ecp_group_init(&g);
  mbedtls_mpi_init(&d);
  mbedtls_ecp_point_init(&Q);
  size_t olen = 0;
  bool ok = mbedtls_ecp_group_load(&g, MBEDTLS_ECP_DP_SECP256R1) == 0
         && mbedtls_ecp_gen_keypair(&g, &d, &Q, empRng, nullptr) == 0
         && mbedtls_mpi_write_binary(&d, par.priv, 32) == 0
         && mbedtls_ecp_point_write_binary(&g, &Q, MBEDTLS_ECP_PF_UNCOMPRESSED, &olen, par.pub, 65) == 0
         && olen == 65;
  mbedtls_ecp_point_free(&Q);
  mbedtls_mpi_free(&d);
  mbedtls_ecp_group_free(&g);
  par.listo = ok;
  if (!ok) { empBorrar(par.priv, sizeof(par.priv)); }
  return ok;
}

// Secreto compartido (32 bytes); falla si la clave publica del otro no es un punto valido de la curva
inline bool empSecreto(const ParEfimero& propio, const uint8_t pubOtro[65], uint8_t z32[32]) {
  if (!propio.listo) return false;
  mbedtls_ecp_group g;
  mbedtls_mpi d, z;
  mbedtls_ecp_point Qp;
  mbedtls_ecp_group_init(&g);
  mbedtls_mpi_init(&d);
  mbedtls_mpi_init(&z);
  mbedtls_ecp_point_init(&Qp);
  bool ok = mbedtls_ecp_group_load(&g, MBEDTLS_ECP_DP_SECP256R1) == 0
         && mbedtls_mpi_read_binary(&d, propio.priv, 32) == 0
         && mbedtls_ecp_point_read_binary(&g, &Qp, pubOtro, 65) == 0
         && mbedtls_ecp_check_pubkey(&g, &Qp) == 0
         && mbedtls_ecdh_compute_shared(&g, &z, &Qp, &d, empRng, nullptr) == 0
         && mbedtls_mpi_write_binary(&z, z32, 32) == 0;
  mbedtls_ecp_point_free(&Qp);
  mbedtls_mpi_free(&z);
  mbedtls_mpi_free(&d);
  mbedtls_ecp_group_free(&g);
  return ok;
}

// De secreto + MAC + las dos publicas salen la clave de cifrado y la de firma
inline void empClaves(const uint8_t z[32], const uint8_t macNodo[6], const uint8_t pubNodo[65],
                      const uint8_t pubHub[65], uint8_t kEnc[32], uint8_t kMac[32]) {
  static const char ETIQ[] = "sentinel-llave-v1";
  uint8_t buf[sizeof(ETIQ) - 1 + 32 + 6 + 65 + 65];
  size_t n = 0;
  memcpy(buf + n, ETIQ, sizeof(ETIQ) - 1); n += sizeof(ETIQ) - 1;
  memcpy(buf + n, z, 32); n += 32;
  memcpy(buf + n, macNodo, 6); n += 6;
  memcpy(buf + n, pubNodo, 65); n += 65;
  memcpy(buf + n, pubHub, 65); n += 65;
  uint8_t k[32];
  empSha256(buf, n, k);
  uint8_t b2[35];
  memcpy(b2, k, 32);
  memcpy(b2 + 32, "enc", 3); empSha256(b2, 35, kEnc);
  memcpy(b2 + 32, "mac", 3); empSha256(b2, 35, kMac);
  empBorrar(buf, sizeof(buf));
  empBorrar(k, sizeof(k));
  empBorrar(b2, sizeof(b2));
}

inline bool empTag(const uint8_t kMac[32], const uint8_t macNodo[6], const uint8_t pubNodo[65],
                   const uint8_t pubHub[65], const uint8_t cifrada[16], uint8_t tag16[16]) {
  uint8_t buf[3 + 6 + 65 + 65 + 16];
  size_t n = 0;
  memcpy(buf + n, "SL1", 3); n += 3;
  memcpy(buf + n, macNodo, 6); n += 6;
  memcpy(buf + n, pubNodo, 65); n += 65;
  memcpy(buf + n, pubHub, 65); n += 65;
  memcpy(buf + n, cifrada, 16); n += 16;
  uint8_t h[32];
  const mbedtls_md_info_t* info = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
  if (!info || mbedtls_md_hmac(info, kMac, 32, buf, n, h) != 0) return false;
  memcpy(tag16, h, 16);
  empBorrar(h, sizeof(h));
  return true;
}

// ---- C3: arma la peticion (va por broadcast) ----
inline void empArmarPeticion(const ParEfimero& nodo, const uint8_t macNodo[6], PaqueteLlave& p) {
  memset(&p, 0, sizeof(p));
  p.magia[0] = 'S';
  p.magia[1] = 'L';
  p.version = 1;
  p.tipo = TIPO_PIDE_LLAVE;
  memcpy(p.macNodo, macNodo, 6);
  memcpy(p.pub, nodo.pub, 65);
}

// ---- concentrador: valida la peticion y arma la entrega ----
inline bool empPeticionValida(const PaqueteLlave& p, const uint8_t macOrigen[6]) {
  return p.magia[0] == 'S' && p.magia[1] == 'L' && p.version == 1 && p.tipo == TIPO_PIDE_LLAVE
      && memcmp(p.macNodo, macOrigen, 6) == 0;
}

inline bool empEntregar(const ParEfimero& hub, const uint8_t macNodo[6], const uint8_t pubNodo[65],
                        const uint8_t llave[16], PaqueteLlave& r) {
  uint8_t z[32], kE[32], kM[32];
  if (!empSecreto(hub, pubNodo, z)) return false;
  empClaves(z, macNodo, pubNodo, hub.pub, kE, kM);
  memset(&r, 0, sizeof(r));
  r.magia[0] = 'S';
  r.magia[1] = 'L';
  r.version = 1;
  r.tipo = TIPO_ENTREGA_LLAVE;
  memcpy(r.macNodo, macNodo, 6);
  memcpy(r.pub, hub.pub, 65);
  for (int i = 0; i < 16; i++) r.cifrada[i] = (uint8_t)(llave[i] ^ kE[i]);
  bool ok = empTag(kM, macNodo, pubNodo, hub.pub, r.cifrada, r.tag);
  empBorrar(z, sizeof(z));
  empBorrar(kE, sizeof(kE));
  empBorrar(kM, sizeof(kM));
  return ok;
}

// La ultima entrega, por si el C3 repite la peticion (pasa mientras el concentrador calcula)
struct CacheEntrega {
  bool valida;
  uint8_t macNodo[6];
  uint8_t pubNodo[65];
  PaqueteLlave respuesta;
  CacheEntrega() : valida(false) { memset(macNodo, 0, 6); memset(pubNodo, 0, 65); memset(&respuesta, 0, sizeof(respuesta)); }
  bool coincide(const uint8_t mac[6], const uint8_t pub[65]) const {
    return valida && memcmp(macNodo, mac, 6) == 0 && memcmp(pubNodo, pub, 65) == 0;
  }
  void guardar(const uint8_t mac[6], const uint8_t pub[65], const PaqueteLlave& r) {
    memcpy(macNodo, mac, 6);
    memcpy(pubNodo, pub, 65);
    respuesta = r;
    valida = true;
  }
  void invalidar() { valida = false; memset(&respuesta, 0, sizeof(respuesta)); }
};

enum EmpResultado { EMP_IGNORAR = 0, EMP_NUEVA = 1, EMP_REPETIDA = 2 };

// Decide que hacer con una peticion. Solo responde con la ventana abierta y con llave cargada.
inline EmpResultado empResponder(bool ventanaAbierta, bool hayLlave, ParEfimero& hub, CacheEntrega& cache,
                                 const uint8_t macOrigen[6], const PaqueteLlave& req,
                                 const uint8_t llave[16], PaqueteLlave& salida) {
  if (!ventanaAbierta || !hayLlave) return EMP_IGNORAR;
  if (!empPeticionValida(req, macOrigen)) return EMP_IGNORAR;
  if (cache.coincide(macOrigen, req.pub)) { salida = cache.respuesta; return EMP_REPETIDA; }
  if (!hub.listo && !empGenerarPar(hub)) return EMP_IGNORAR;
  if (!empEntregar(hub, macOrigen, req.pub, llave, salida)) return EMP_IGNORAR;
  cache.guardar(macOrigen, req.pub, salida);
  return EMP_NUEVA;
}

// ---- C3: abre la entrega; solo vale si viene del que respondio a SU peticion ----
inline bool empAbrir(const ParEfimero& nodo, const uint8_t macNodo[6], const PaqueteLlave& e, uint8_t llave[16]) {
  if (e.magia[0] != 'S' || e.magia[1] != 'L' || e.version != 1 || e.tipo != TIPO_ENTREGA_LLAVE) return false;
  if (memcmp(e.macNodo, macNodo, 6) != 0) return false;
  uint8_t z[32], kE[32], kM[32], tag[16];
  if (!empSecreto(nodo, e.pub, z)) return false;
  empClaves(z, macNodo, nodo.pub, e.pub, kE, kM);
  bool ok = empTag(kM, macNodo, nodo.pub, e.pub, e.cifrada, tag) && empIgual(tag, e.tag, 16);
  if (ok) for (int i = 0; i < 16; i++) llave[i] = (uint8_t)(e.cifrada[i] ^ kE[i]);
  empBorrar(z, sizeof(z));
  empBorrar(kE, sizeof(kE));
  empBorrar(kM, sizeof(kM));
  return ok;
}

#endif  // EMPAREJADO_ECDH

// Boton mantenido: dispara una sola vez al cumplir el tiempo; hay que soltarlo para volver a disparar
struct BotonLargo {
  bool presionado;
  bool disparado;
  unsigned long t0;
  BotonLargo() : presionado(false), disparado(false), t0(0) {}
  bool actualizar(bool pulsado, unsigned long ahora, unsigned long umbralMs) {
    if (!pulsado) { presionado = false; disparado = false; return false; }
    if (!presionado) { presionado = true; disparado = false; t0 = ahora; return false; }
    if (!disparado && (unsigned long)(ahora - t0) >= umbralMs) { disparado = true; return true; }
    return false;
  }
};
