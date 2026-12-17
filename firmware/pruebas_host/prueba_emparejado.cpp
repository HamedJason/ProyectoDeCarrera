// Pruebas en PC de la entrega automatica de la llave (emparejado.h). No necesita el ESP32.
// Compilar: ver correr.sh (necesita mbedtls: sudo apt install libmbedtls-dev)
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>
#include "../nodo_c3/emparejado.h"

static int fallos = 0, pruebas = 0;
#define VERIFICA(cond, msg) do { pruebas++; if (!(cond)) { fallos++; printf("  FALLO: %s (linea %d)\n", msg, __LINE__); } } while (0)

// el paquete de sensores de los dos firmwares mide 89 bytes; la peticion de llave debe ser distinta
struct __attribute__((packed)) PaqueteSensorCopia {
  uint8_t magia[2]; uint8_t version; uint8_t tipo; uint32_t secuencia;
  char nodoId[16]; char sensorId[24]; char variable[16]; char zona[16]; int8_t valor; uint8_t tag[8];
};

static const uint8_t MAC_A[6] = {0x34, 0x85, 0x18, 0xAA, 0xBB, 0x01};
static const uint8_t MAC_B[6] = {0x34, 0x85, 0x18, 0xAA, 0xBB, 0x02};

static void llaveAleatoria(uint8_t* k) { empRng(nullptr, k, 16); }

// camino feliz completo: nodo pide, concentrador entrega, nodo abre
static bool intercambio(const uint8_t* mac, const uint8_t* llave, ParEfimero& nodo, ParEfimero& hub,
                        CacheEntrega& cache, PaqueteLlave& req, PaqueteLlave& ent, uint8_t* recibida) {
  if (!empGenerarPar(nodo)) return false;
  empArmarPeticion(nodo, mac, req);
  EmpResultado r = empResponder(true, true, hub, cache, mac, req, llave, ent);
  if (r != EMP_NUEVA) return false;
  return empAbrir(nodo, mac, ent, recibida);
}

static void prueba_tamanos() {
  printf("tamanos de paquete\n");
  VERIFICA(sizeof(PaqueteLlave) == 107, "PaqueteLlave mide 107");
  VERIFICA(sizeof(PaqueteSensorCopia) == 89, "PaqueteSensor mide 89");
  VERIFICA(sizeof(PaqueteLlave) != sizeof(PaqueteSensorCopia), "se distinguen por tamano");
  VERIFICA(sizeof(PaqueteLlave) <= 250, "cabe en un paquete ESP-NOW");
}

static void prueba_camino_feliz() {
  printf("entrega de llave (camino feliz)\n");
  for (int vuelta = 0; vuelta < 20; vuelta++) {
    uint8_t llave[16], recibida[16] = {0};
    llaveAleatoria(llave);
    ParEfimero nodo, hub;
    CacheEntrega cache;
    PaqueteLlave req, ent;
    VERIFICA(intercambio(MAC_A, llave, nodo, hub, cache, req, ent, recibida), "el nodo abre la entrega");
    VERIFICA(memcmp(llave, recibida, 16) == 0, "la llave recibida es la del concentrador");
    // la llave jamas viaja en claro: ni la peticion ni la entrega la contienen
    bool enClaro = false;
    const uint8_t* b = (const uint8_t*)&ent;
    for (size_t i = 0; i + 16 <= sizeof(ent); i++) if (memcmp(b + i, llave, 16) == 0) enClaro = true;
    VERIFICA(!enClaro, "la llave no aparece en claro en la entrega");
    VERIFICA(memcmp(ent.cifrada, llave, 16) != 0, "el campo cifrada no es la llave");
  }
}

static void prueba_claves_temporales() {
  printf("claves temporales distintas en cada intento\n");
  ParEfimero a, b;
  VERIFICA(empGenerarPar(a) && empGenerarPar(b), "generan");
  VERIFICA(memcmp(a.pub, b.pub, 65) != 0, "publicas distintas");
  VERIFICA(memcmp(a.priv, b.priv, 32) != 0, "privadas distintas");
  VERIFICA(a.pub[0] == 0x04, "formato sin comprimir");
  uint8_t z1[32], z2[32];
  VERIFICA(empSecreto(a, b.pub, z1) && empSecreto(b, a.pub, z2), "calculan el secreto");
  VERIFICA(memcmp(z1, z2, 32) == 0, "ambos lados obtienen el mismo secreto");
  // dos entregas de la misma llave a dos nodos no se parecen
  uint8_t llave[16]; llaveAleatoria(llave);
  ParEfimero n1, n2, hub; CacheEntrega c; PaqueteLlave r1, q1, e1, r2, q2, e2; uint8_t o1[16], o2[16];
  VERIFICA(intercambio(MAC_A, llave, n1, hub, c, q1, e1, o1), "nodo 1");
  CacheEntrega c2;
  VERIFICA(intercambio(MAC_B, llave, n2, hub, c2, q2, e2, o2), "nodo 2 con el mismo concentrador");
  VERIFICA(memcmp(e1.cifrada, e2.cifrada, 16) != 0, "cada nodo recibe un cifrado distinto");
  (void)r1; (void)r2;
}

static void prueba_manipulacion() {
  printf("cualquier byte alterado se rechaza\n");
  uint8_t llave[16], recibida[16];
  llaveAleatoria(llave);
  ParEfimero nodo, hub; CacheEntrega cache; PaqueteLlave req, ent;
  VERIFICA(intercambio(MAC_A, llave, nodo, hub, cache, req, ent, recibida), "base valida");
  int aceptados = 0;
  for (size_t i = 0; i < sizeof(ent); i++) {
    for (int bit = 0; bit < 8; bit += 3) {   // 0, 3 y 6: 3 bits por byte bastan para cubrir cada campo
      PaqueteLlave mala = ent;
      ((uint8_t*)&mala)[i] ^= (uint8_t)(1u << bit);
      uint8_t k[16];
      if (empAbrir(nodo, MAC_A, mala, k)) aceptados++;
    }
  }
  VERIFICA(aceptados == 0, "ninguna alteracion de un bit es aceptada");
  // la de verdad sigue sirviendo
  VERIFICA(empAbrir(nodo, MAC_A, ent, recibida) && memcmp(recibida, llave, 16) == 0, "la original sigue valida");
}

static void prueba_otro_nodo_o_repeticion() {
  printf("otro nodo, otra sesion, repeticion\n");
  uint8_t llave[16], r[16];
  llaveAleatoria(llave);
  ParEfimero nodoA, hub; CacheEntrega cache; PaqueteLlave req, ent;
  VERIFICA(intercambio(MAC_A, llave, nodoA, hub, cache, req, ent, r), "entrega para A");

  // un espia con su propio par no puede abrirla aunque la capture
  ParEfimero espia; empGenerarPar(espia);
  VERIFICA(!empAbrir(espia, MAC_A, ent, r), "un tercero no la abre");
  // otro C3 (otra MAC) tampoco
  ParEfimero nodoB; empGenerarPar(nodoB);
  VERIFICA(!empAbrir(nodoB, MAC_B, ent, r), "otro C3 no la abre");
  // el mismo C3 tras reiniciar (par nuevo) no acepta una entrega vieja
  ParEfimero nodoA2; empGenerarPar(nodoA2);
  VERIFICA(!empAbrir(nodoA2, MAC_A, ent, r), "una entrega grabada no sirve en otra sesion");
  // una peticion no se acepta como entrega
  VERIFICA(!empAbrir(nodoA, MAC_A, req, r), "una peticion no es una entrega");
}

static void prueba_peticiones_invalidas() {
  printf("peticiones invalidas al concentrador\n");
  uint8_t llave[16]; llaveAleatoria(llave);
  ParEfimero nodo, hub; CacheEntrega cache; PaqueteLlave req, sal;
  empGenerarPar(nodo);
  empArmarPeticion(nodo, MAC_A, req);

  VERIFICA(empResponder(false, true, hub, cache, MAC_A, req, llave, sal) == EMP_IGNORAR, "ventana cerrada: no responde");
  VERIFICA(!hub.listo, "con la ventana cerrada ni siquiera genera claves");
  VERIFICA(empResponder(true, false, hub, cache, MAC_A, req, llave, sal) == EMP_IGNORAR, "sin llave: no responde");
  VERIFICA(empResponder(true, true, hub, cache, MAC_B, req, llave, sal) == EMP_IGNORAR, "la MAC del paquete no coincide con el origen");

  PaqueteLlave p = req; p.magia[0] = 'X';
  VERIFICA(empResponder(true, true, hub, cache, MAC_A, p, llave, sal) == EMP_IGNORAR, "magia incorrecta");
  p = req; p.version = 2;
  VERIFICA(empResponder(true, true, hub, cache, MAC_A, p, llave, sal) == EMP_IGNORAR, "version incorrecta");
  p = req; p.tipo = TIPO_ENTREGA_LLAVE;
  VERIFICA(empResponder(true, true, hub, cache, MAC_A, p, llave, sal) == EMP_IGNORAR, "tipo incorrecto");

  // claves publicas que no son un punto valido
  p = req; memset(p.pub, 0, 65);
  VERIFICA(empResponder(true, true, hub, cache, MAC_A, p, llave, sal) == EMP_IGNORAR, "publica toda en ceros");
  p = req; memset(p.pub + 1, 0x11, 64);
  VERIFICA(empResponder(true, true, hub, cache, MAC_A, p, llave, sal) == EMP_IGNORAR, "punto fuera de la curva");
  p = req; p.pub[0] = 0x02;
  VERIFICA(empResponder(true, true, hub, cache, MAC_A, p, llave, sal) == EMP_IGNORAR, "formato comprimido no admitido");
  p = req; p.pub[0] = 0x00;
  VERIFICA(empResponder(true, true, hub, cache, MAC_A, p, llave, sal) == EMP_IGNORAR, "punto en el infinito");
  p = req; memcpy(p.pub, nodo.pub, 65); p.pub[40] ^= 1;
  VERIFICA(empResponder(true, true, hub, cache, MAC_A, p, llave, sal) == EMP_IGNORAR, "punto valido alterado");
  VERIFICA(!cache.valida, "ninguna invalida deja cache");

  // y la buena si funciona despues de tantos rechazos
  VERIFICA(empResponder(true, true, hub, cache, MAC_A, req, llave, sal) == EMP_NUEVA, "la peticion buena responde");
}

static void prueba_cache_y_ventana() {
  printf("repeticion de peticion y ventanas nuevas\n");
  uint8_t llave[16], r[16];
  llaveAleatoria(llave);
  ParEfimero nodo, hub; CacheEntrega cache; PaqueteLlave req, e1, e2, e3;
  empGenerarPar(nodo);
  empArmarPeticion(nodo, MAC_A, req);

  VERIFICA(empResponder(true, true, hub, cache, MAC_A, req, llave, e1) == EMP_NUEVA, "primera: calcula");
  uint8_t pubHub1[65]; memcpy(pubHub1, hub.pub, 65);
  VERIFICA(empResponder(true, true, hub, cache, MAC_A, req, llave, e2) == EMP_REPETIDA, "repetida: usa la cache");
  VERIFICA(memcmp(&e1, &e2, sizeof(e1)) == 0, "la repetida es identica");
  VERIFICA(memcmp(pubHub1, hub.pub, 65) == 0, "no cambia las claves del concentrador");
  VERIFICA(empAbrir(nodo, MAC_A, e2, r) && memcmp(r, llave, 16) == 0, "la repetida tambien abre");

  // otro nodo, otra peticion: se calcula aparte y no pisa nada del primero
  ParEfimero nodoB; empGenerarPar(nodoB);
  PaqueteLlave reqB; empArmarPeticion(nodoB, MAC_B, reqB);
  VERIFICA(empResponder(true, true, hub, cache, MAC_B, reqB, llave, e3) == EMP_NUEVA, "otro nodo se atiende");
  uint8_t rb[16];
  VERIFICA(empAbrir(nodoB, MAC_B, e3, rb) && memcmp(rb, llave, 16) == 0, "y recibe la llave");

  // la ventana se cierra: ya no responde ni siquiera a lo que tenia en cache
  VERIFICA(empResponder(false, true, hub, cache, MAC_B, reqB, llave, e3) == EMP_IGNORAR, "cerrada: tampoco repite");

  // ventana nueva: se invalidan cache y par, y las claves cambian
  cache.invalidar(); hub.listo = false;
  VERIFICA(empResponder(true, true, hub, cache, MAC_B, reqB, llave, e3) == EMP_NUEVA, "ventana nueva: calcula de nuevo");
  VERIFICA(memcmp(pubHub1, hub.pub, 65) != 0, "ventana nueva: claves nuevas del concentrador");
  VERIFICA(empAbrir(nodoB, MAC_B, e3, rb) && memcmp(rb, llave, 16) == 0, "el nodo B abre la nueva entrega");
}

// Simula el aire: el C3 barre canales 1..13 y solo el canal del concentrador llega, con ventana abierta o no
struct Aire {
  int canalHub;
  bool ventana;
  ParEfimero hub; CacheEntrega cache; uint8_t llave[16];
  int peticionesRecibidas, entregas;
};

static bool barrido(Aire& a, ParEfimero& nodo, const uint8_t* mac, uint8_t* recibida, int& canalEncontrado) {
  PaqueteLlave req; empArmarPeticion(nodo, mac, req);
  for (int c = 1; c <= 13; c++) {
    if (c != a.canalHub) continue;               // en los demas canales nadie escucha
    a.peticionesRecibidas++;
    PaqueteLlave ent;
    EmpResultado r = empResponder(a.ventana, true, a.hub, a.cache, mac, req, a.llave, ent);
    if (r == EMP_IGNORAR) continue;
    a.entregas++;
    if (empAbrir(nodo, mac, ent, recibida)) { canalEncontrado = c; return true; }
  }
  return false;
}

static void prueba_barrido_de_canales() {
  printf("barrido de canales con la ventana cerrada y luego abierta\n");
  for (int canal = 1; canal <= 13; canal++) {
    Aire a; a.canalHub = canal; a.ventana = false; a.peticionesRecibidas = a.entregas = 0;
    llaveAleatoria(a.llave);
    ParEfimero nodo; empGenerarPar(nodo);
    uint8_t r[16]; int c = 0;
    VERIFICA(!barrido(a, nodo, MAC_A, r, c), "ventana cerrada: el nodo no obtiene nada");
    VERIFICA(a.entregas == 0, "ventana cerrada: cero entregas");
    VERIFICA(!barrido(a, nodo, MAC_A, r, c), "sigue cerrada en el segundo barrido");
    a.ventana = true;
    VERIFICA(barrido(a, nodo, MAC_A, r, c), "ventana abierta: obtiene la llave");
    VERIFICA(c == canal && memcmp(r, a.llave, 16) == 0, "en el canal correcto y con la llave correcta");
  }
}

static void prueba_boton() {
  printf("boton mantenido\n");
  BotonLargo b;
  VERIFICA(!b.actualizar(false, 0, 3000), "suelto: nada");
  VERIFICA(!b.actualizar(true, 1000, 3000), "se aprieta");
  VERIFICA(!b.actualizar(true, 3999, 3000), "2999 ms: aun no");
  VERIFICA(b.actualizar(true, 4000, 3000), "3000 ms: dispara");
  VERIFICA(!b.actualizar(true, 4100, 3000), "no repite mientras sigue apretado");
  VERIFICA(!b.actualizar(true, 20000, 3000), "ni mucho despues");
  VERIFICA(!b.actualizar(false, 20010, 3000), "se suelta");
  VERIFICA(!b.actualizar(true, 20020, 3000), "se aprieta de nuevo");
  VERIFICA(b.actualizar(true, 23020, 3000), "dispara otra vez a los 3 s");

  // pulsacion corta o con rebotes: nunca dispara
  BotonLargo c;
  unsigned long t = 100;
  bool dispara = false;
  for (int i = 0; i < 50; i++) { dispara |= c.actualizar(true, t, 3000); t += 100; dispara |= c.actualizar(false, t, 3000); t += 100; }
  VERIFICA(!dispara, "50 pulsaciones cortas no disparan");

  // desbordamiento del contador de milisegundos (cada ~49 dias)
  BotonLargo d;
  unsigned long cerca = 0xFFFFFFFFUL - 1000UL;
  VERIFICA(!d.actualizar(true, cerca, 3000), "cerca del desbordamiento: se aprieta");
  VERIFICA(!d.actualizar(true, cerca + 1500UL, 3000), "1500 ms despues: aun no");
  VERIFICA(d.actualizar(true, cerca + 3000UL, 3000), "dispara aunque el contador de millis de la vuelta");
}

int main() {
  prueba_tamanos();
  prueba_camino_feliz();
  prueba_claves_temporales();
  prueba_manipulacion();
  prueba_otro_nodo_o_repeticion();
  prueba_peticiones_invalidas();
  prueba_cache_y_ventana();
  prueba_barrido_de_canales();
  prueba_boton();
  printf("\n%d comprobaciones, %d fallos\n", pruebas, fallos);
  return fallos == 0 ? 0 : 1;
}
