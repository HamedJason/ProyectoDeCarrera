// Prueba en PC de la logica de cola_flash.h con un LittleFS y un Preferences simulados (archivos reales en un
// directorio temporal). Compilar y correr con:  ./correr.sh
#define COLA_PRUEBA_HOST
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <map>
#include <unistd.h>
#include <sys/stat.h>
#include <sys/types.h>

static std::string RAIZ;

class File {
 public:
  File() {}
  File(FILE* f) : f_(f) {}
  explicit operator bool() const { return f_ != nullptr; }
  size_t write(const uint8_t* d, size_t n) { return fwrite(d, 1, n, f_); }
  size_t read(uint8_t* d, size_t n) { return fread(d, 1, n, f_); }
  bool seek(uint32_t p) { return fseek(f_, p, SEEK_SET) == 0; }
  size_t size() { long a = ftell(f_); fseek(f_, 0, SEEK_END); long n = ftell(f_); fseek(f_, a, SEEK_SET); return n; }
  void close() { if (f_) { fclose(f_); f_ = nullptr; } }
 private:
  FILE* f_ = nullptr;
};
struct FSFalso {
  bool begin(bool) { mkdir(RAIZ.c_str(), 0755); return true; }
  File open(const char* ruta, const char* modo) { return File(fopen((RAIZ + ruta).c_str(), strcmp(modo, "a") == 0 ? "ab" : strcmp(modo, "w") == 0 ? "wb" : "rb")); }
  bool exists(const char* ruta) { return access((RAIZ + ruta).c_str(), F_OK) == 0; }
  bool remove(const char* ruta) { return unlink((RAIZ + ruta).c_str()) == 0; }
  bool rename(const char* a, const char* b) { return ::rename((RAIZ + a).c_str(), (RAIZ + b).c_str()) == 0; }
} LittleFS;

// "NVS" persistente en un archivo, para simular que sobrevive a los reinicios
struct Preferences {
  uint32_t getUInt(const char* k, uint32_t def) {
    FILE* f = fopen((RAIZ + "/nvs_" + k).c_str(), "rb"); if (!f) return def; uint32_t v = def; if (fread(&v, 4, 1, f) != 1) v = def; fclose(f); return v; }
  void putUInt(const char* k, uint32_t v) { FILE* f = fopen((RAIZ + "/nvs_" + k).c_str(), "wb"); fwrite(&v, 4, 1, f); fclose(f); }
};

#include "../nodo_sensor/cola_flash.h"

static int fallos = 0, aciertos = 0;
#define VERIFICAR(cond, msg) do { if (cond) { aciertos++; } else { fallos++; printf("  FALLO: %s  (linea %d)\n", msg, __LINE__); } } while (0)

static RegistroCola evento(uint32_t n, int16_t valor = 1, uint8_t banderas = 0) {
  RegistroCola r; memset(&r, 0, sizeof(r));
  r.arranque = 0xABCD1234; r.numero = n; r.valor = valor; r.banderas = banderas; r.ms = n * 10; r.tsUnix = 0;
  strcpy(r.variable, "estado_puerta"); strcpy(r.zona, "entrada"); strcpy(r.sensorId, "sensor-puerta-01"); strcpy(r.nodoId, "c3-aa11");
  return r;
}
static void limpiar() { std::string c = "rm -rf " + RAIZ; system(c.c_str()); mkdir(RAIZ.c_str(), 0755); }
static uint32_t tamArchivo() { struct stat s; return stat((RAIZ + "/cola.bin").c_str(), &s) == 0 ? (uint32_t)s.st_size : 0; }

int main() {
  char t[] = "/tmp/cola_prueba_XXXXXX"; RAIZ = mkdtemp(t);
  Preferences prefs;

  printf("1. Orden FIFO, persistencia entre reinicios y cursor\n");
  { limpiar(); ColaFlash c; VERIFICAR(c.iniciar(&prefs), "iniciar");
    for (uint32_t i = 1; i <= 5; i++) VERIFICAR(c.agregar(evento(i)), "agregar");
    VERIFICAR(c.pendientes() == 5, "5 pendientes");
    RegistroCola r; VERIFICAR(c.siguiente(r) && r.numero == 1, "el primero es el 1");
    c.confirmar(); c.confirmar();
    ColaFlash d; VERIFICAR(d.iniciar(&prefs), "reiniciar");   // simula un reinicio del ESP32
    VERIFICAR(d.pendientes() == 3, "tras reiniciar quedan 3");
    VERIFICAR(d.siguiente(r) && r.numero == 3, "el siguiente es el 3 (no se repiten los confirmados)");
    VERIFICAR(strcmp(r.sensorId, "sensor-puerta-01") == 0 && r.arranque == 0xABCD1234, "los campos sobreviven"); }

  printf("2. Al confirmar todo el archivo queda vacio\n");
  { limpiar(); ColaFlash c; c.iniciar(&prefs); c.agregar(evento(1)); c.agregar(evento(2));
    RegistroCola r; c.siguiente(r); c.confirmar(); c.siguiente(r); c.confirmar();
    VERIFICAR(c.pendientes() == 0 && tamArchivo() == 0, "vacio"); c.agregar(evento(3));
    ColaFlash d; d.iniciar(&prefs); VERIFICAR(d.pendientes() == 1 && d.siguiente(r) && r.numero == 3, "se puede seguir usando"); }

  printf("3. Corte de luz con un registro a medias al final: se recorta y la alineacion se conserva\n");
  { limpiar(); { ColaFlash c; c.iniciar(&prefs); c.agregar(evento(1)); c.agregar(evento(2)); }
    FILE* f = fopen((RAIZ + "/cola.bin").c_str(), "ab"); uint8_t basura[40]; memset(basura, 0x55, 40); fwrite(basura, 1, 40, f); fclose(f);
    ColaFlash d; VERIFICAR(d.iniciar(&prefs), "iniciar con cola cortada");
    VERIFICAR(d.pendientes() == 2, "los 2 completos se conservan"); VERIFICAR(tamArchivo() == 2 * 96, "tamano recortado");
    d.agregar(evento(3)); RegistroCola r; d.siguiente(r); d.confirmar(); d.siguiente(r); d.confirmar(); d.siguiente(r);
    VERIFICAR(r.numero == 3, "el nuevo se lee bien (sin desalineacion)"); }

  printf("4. Un registro danado (bit volteado) se salta y los demas se conservan\n");
  { limpiar(); { ColaFlash c; c.iniciar(&prefs); for (uint32_t i = 1; i <= 3; i++) c.agregar(evento(i)); }
    FILE* f = fopen((RAIZ + "/cola.bin").c_str(), "r+b"); fseek(f, 96 + 30, SEEK_SET); uint8_t b = 0xFF; fwrite(&b, 1, 1, f); fclose(f);
    ColaFlash d; d.iniciar(&prefs); RegistroCola r;
    VERIFICAR(d.siguiente(r) && r.numero == 1, "1 ok"); d.confirmar();
    VERIFICAR(d.siguiente(r) && r.numero == 3, "el 2 estaba danado: se salta y sigue el 3"); d.confirmar();
    VERIFICAR(d.pendientes() == 0, "vacio"); }

  printf("5. Reenvio tras caida entre enviar y confirmar: el evento sigue pendiente (el servidor lo dedupica por uid)\n");
  { limpiar(); ColaFlash c; c.iniciar(&prefs); c.agregar(evento(1)); RegistroCola r; c.siguiente(r);
    /* se 'envia' pero el reinicio ocurre antes de confirmar() */
    ColaFlash d; d.iniciar(&prefs); VERIFICAR(d.pendientes() == 1 && d.siguiente(r) && r.numero == 1, "sigue pendiente, mismo uid"); }

  printf("6. Cola llena: primero se compacta lo confirmado, sin perder nada\n");
  { limpiar(); ColaFlash c; c.iniciar(&prefs, "/cola.bin", 20); RegistroCola r;
    for (uint32_t i = 1; i <= 20; i++) c.agregar(evento(i));
    for (int i = 0; i < 12; i++) { c.siguiente(r); c.confirmar(); }
    VERIFICAR(c.agregar(evento(21)), "agregar con tope alcanzado");
    VERIFICAR(c.perdidos() == 0, "no se perdio nada: solo se quitaron confirmados");
    VERIFICAR(c.pendientes() == 9 && c.siguiente(r) && r.numero == 13, "quedan 13..21"); }

  printf("7. Cola llena sin nada confirmado: se descartan los mas antiguos y se cuentan\n");
  { limpiar(); ColaFlash c; c.iniciar(&prefs, "/cola.bin", 20); RegistroCola r;
    for (uint32_t i = 1; i <= 25; i++) c.agregar(evento(i));
    VERIFICAR(c.perdidos() == 5, "se descartaron 5 (un cuarto del tope)");
    VERIFICAR(c.pendientes() == 20 && c.siguiente(r) && r.numero == 6, "queda del 6 al 25");
    ColaFlash d; d.iniciar(&prefs, "/cola.bin", 20); VERIFICAR(d.pendientes() == 20, "persistente tras compactar"); }

  printf("8. Bandera de disparo y hora conservadas\n");
  { limpiar(); ColaFlash c; c.iniciar(&prefs); RegistroCola e = evento(9, 1, COLA_BANDERA_DISPARO); e.tsUnix = 1795000000; c.agregar(e);
    ColaFlash d; d.iniciar(&prefs); RegistroCola r; d.siguiente(r);
    VERIFICAR((r.banderas & COLA_BANDERA_DISPARO) && r.tsUnix == 1795000000 && r.valor == 1, "campos intactos"); }

  printf("9. Mil eventos con reinicios aleatorios: nada se pierde ni se repite fuera de los reenvios\n");
  { limpiar(); srand(42); uint32_t siguienteEvento = 1, esperado = 1, enviadosOk = 0; ColaFlash* c = new ColaFlash(); c->iniciar(&prefs, "/cola.bin", 4000);
    for (int paso = 0; paso < 3000; paso++) {
      int op = rand() % 10; RegistroCola r;
      if (op < 5 && siguienteEvento <= 1000) { c->agregar(evento(siguienteEvento++)); }
      else if (op < 9) { if (c->siguiente(r)) { VERIFICAR(r.numero == esperado, "entrega en orden y sin saltos ni repetidos"); esperado++; c->confirmar(); enviadosOk++; } }
      else { delete c; c = new ColaFlash(); c->iniciar(&prefs, "/cola.bin", 4000); }   // reinicio
    }
    RegistroCola r; while (c->siguiente(r)) { VERIFICAR(r.numero == esperado, "vaciado final en orden"); esperado++; c->confirmar(); }
    VERIFICAR(esperado == siguienteEvento, "se entregaron en orden todos los capturados"); VERIFICAR(c->perdidos() == 0, "ninguno perdido"); delete c; }

  std::string rm = std::string("rm -rf ") + RAIZ; system(rm.c_str());
  printf("\nResultado: %d verificaciones correctas, %d fallos\n", aciertos, fallos);
  return fallos ? 1 : 0;
}
