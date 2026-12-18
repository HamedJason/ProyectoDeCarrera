// Nodo periferico ESP32-C3: lee un sensor (MC-38 o AM312 en el GPIO 4) y manda cada evento por ESP-NOW
//el concentrador decide si suena la alarma y avisa al backend; el C3 no usa Internet
// se configura por Monitor Serie (115200): ver, olvidar, llave, reiniciar
//Casi todo el tiempo duerme con la radio apagada y despierta por el sensor o por el latido
#include <WiFi.h>
#include <Preferences.h>
#include <esp_now.h>
#include <mbedtls/md.h>
#include <mbedtls/sha256.h>
#include <esp_wifi.h>
#include <esp_idf_version.h>
#include <esp_sleep.h>
#include <driver/gpio.h>
#if ESP_IDF_VERSION >= ESP_IDF_VERSION_VAL(5, 0, 0)
#include <esp_mac.h>
#else
#include <esp_system.h>
#endif

#include "emparejado.h"

// Lugar del nodo (opcional)
const char* ZONA = "";

//pin del MC-38 (va entre el pin y GND)
const int PINES_CONTACTOS[] = { 4 };
const int NUM_CONTACTOS = sizeof(PINES_CONTACTOS) / sizeof(PINES_CONTACTOS[0]);
const int MAX_CONTACTOS = 6;

// un solo sensor por C3: se activa solo uno porque comparten el GPIO 4
const bool USA_PIR = false;
const bool USA_CONTACTOS = true;
static_assert(!(USA_PIR && USA_CONTACTOS), "El PIR y el contacto comparten el GPIO 4: activa solo uno");
const int NUM_ACTIVOS = USA_CONTACTOS ? NUM_CONTACTOS : 0;

const int PIN_PIR = 4;
const int PIN_LED = -1;

//Suspension ligera: baja el consumo de ~60 mA a ~0.2 mA
const bool USAR_SUENO = true;

// Solo para estimar el consumo con el USB conectado (no duerme)
const bool MODO_MEDICION = false;
const float I_ACTIVO_MA = 70.0;
const float I_DORMIDO_MA = 0.17;
const bool PULLUP_EXTERNO = true;

//debe coincidir con el concentrador; sin llave no transmite
const bool USAR_CIFRADO = true;

// con la casa desarmada el PIR pregunta antes de descartar el movimiento
const bool PIR_VERIFICA_ARMADO = true;
const unsigned long PIR_VERIFICA_TIMEOUT_MS = 2000;

const unsigned long DEBOUNCE_MS = 50;
const unsigned long BLOQUEO_PIR_MS = 8000;
const unsigned long PIR_ESTABILIZACION_MS = 45000;

//Latido: el backend da un nodo por perdido a los 120 s
const unsigned long INTERVALO_LATIDO_MS = USA_PIR ? 20000UL : 60000UL;

const int POTENCIA_TX_CUARTOS_DBM = 0;
const unsigned long VENTANA_CONSOLA_MS = 15000;
const unsigned long ESPERA_ARMADO_MS = 30;
const unsigned long BUSQUEDA_MAX_MS = 60000;
// con eventos esperando se reintenta mas seguido para entregarlos pronto al volver el concentrador
const unsigned long BUSQUEDA_MAX_CON_EVENTOS_MS = 10000;
// con el canal conocido solo se prueba ese; el barrido de los 13 canales se hace cada 4 intentos
const int INTENTOS_ENTRE_BARRIDOS = 4;
// con eventos esperando se barren los 13 canales mas seguido: el concentrador puede volver en otro canal
// (al reiniciar arranca en el 1 y pasa al de la red al conectar el Wi-Fi)
const int INTENTOS_ENTRE_BARRIDOS_CON_EVENTOS = 2;
const unsigned long ESPERA_CONFIRMACION_MS = 80;
const unsigned long ESPERA_RESPUESTA_MS = 100;
const int  REINTENTOS_ENVIO = 3;
const int  FALLOS_PARA_REBUSCAR = 3;
const unsigned long INTERVALO_BUSQUEDA_MS = 2000;
// sin concentrador: busca despierto unos minutos y luego duerme entre intentos (cada vez mas espaciados)
const unsigned long BUSQUEDA_ACTIVA_SIN_PAREJA_MS = 180000UL;
const unsigned long BUSQUEDA_MAX_SIN_PAREJA_MS = 20000UL;
// al pedir la llave: espera por canal (el concentrador calcula antes de contestar)
const unsigned long ESPERA_LLAVE_MS = 350;
// true: sin llave, el C3 se la pide al concentrador cuando este tiene abierta su ventana de emparejar
// false: la llave se copia a mano con el comando llave
const bool RECIBIR_LLAVE_AUTOMATICA = true;

// Tipos de paquete (iguales en el concentrador)
const uint8_t TIPO_EVENTO    = 1;
const uint8_t TIPO_ESTADO    = 2;
const uint8_t TIPO_HOLA      = 3;
const uint8_t TIPO_EMPAREJAR = 4;
const uint8_t TIPO_RESPUESTA = 5;
const uint8_t TIPO_ARMADO    = 6;

//paquete ESP-NOW de tamano fijo; tag = firma HMAC
struct __attribute__((packed)) PaqueteSensor {
  uint8_t  magia[2];
  uint8_t  version;
  uint8_t  tipo;
  uint32_t secuencia;
  char     nodoId[16];
  char     sensorId[24];
  char     variable[16];
  char     zona[16];
  int8_t   valor;
  uint8_t  tag[8];
};
#if EMPAREJADO_ECDH
static_assert(sizeof(PaqueteLlave) != sizeof(PaqueteSensor), "se distinguen por el tamano");
#endif

const uint8_t MAC_BROADCAST[6] = { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };

char NODO_ID[16];
char ID_PIR[24];
char contactoId[MAX_CONTACTOS][24];
char macPropia[13];

int  contactoEstable[MAX_CONTACTOS];
int  contactoPrevio[MAX_CONTACTOS];
unsigned long tCambioContacto[MAX_CONTACTOS];

volatile bool pirPulso = false;
bool pirListo = false;
int  pirPrevio = LOW;
unsigned long tUltimoPir = 0;

Preferences prefs;

const size_t LARGO_TAG = 8;
// una llave por instalacion, guardada en flash; de ella salen las demas
uint8_t llaveMaestra[16];
uint8_t pmkDerivada[16];
uint8_t llaveFirma[32];
bool cifradoActivo = false;

//Deriva PMK, LMK y llave de firma con SHA-256
void derivarLlave(const char* etiqueta, const uint8_t* extra, size_t nExtra, uint8_t* salida32) {
  uint8_t buf[40];
  size_t n = 16;
  memcpy(buf, llaveMaestra, 16);
  size_t l = strlen(etiqueta);
  memcpy(buf + n, etiqueta, l); n += l;
  if (extra && nExtra) { memcpy(buf + n, extra, nExtra); n += nExtra; }
  mbedtls_sha256(buf, n, salida32, 0);
}

// LMK propia de cada nodo (llave + su MAC)
void lmkDeNodo(const uint8_t* macNodo, uint8_t* lmk16) {
  uint8_t h[32];
  derivarLlave("lmk", macNodo, 6, h);
  memcpy(lmk16, h, 16);
}

//firma HMAC-SHA256 recortada a 8 bytes
bool hmacPaquete(const PaqueteSensor* p, uint8_t* tag8) {
  uint8_t h[32];
  const mbedtls_md_info_t* info = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
  if (mbedtls_md_hmac(info, llaveFirma, 32, (const uint8_t*)p, sizeof(PaqueteSensor) - LARGO_TAG, h) != 0) return false;
  memcpy(tag8, h, LARGO_TAG);
  return true;
}

void firmarPaquete(PaqueteSensor* p) {
  memset(p->tag, 0, LARGO_TAG);
  if (!cifradoActivo) return;
  hmacPaquete(p, p->tag);
}

// valida la firma comparando en tiempo constante
bool paqueteAutentico(const PaqueteSensor* p) {
  if (!cifradoActivo) return true;
  uint8_t esperado[8];
  if (!hmacPaquete(p, esperado)) return false;
  uint8_t d = 0;
  for (size_t i = 0; i < LARGO_TAG; i++) d |= esperado[i] ^ p->tag[i];
  return d == 0;
}

//Lee la llave de flash; sin ella no hay cifrado ni transmision
void cargarLlave() {
  cifradoActivo = false;
  if (!USAR_CIFRADO) {
    Serial.println("[Seguridad] Cifrado desactivado en el codigo (USAR_CIFRADO).");
    return;
  }
  if (prefs.getBytesLength("llave") != 16) {
    if (RECIBIR_LLAVE_AUTOMATICA && EMPAREJADO_ECDH) {
      Serial.println("[Seguridad] Sin llave: se pedira al concentrador al emparejar (o copiala con: llave <32 digitos>).");
    } else {
      Serial.println("[Seguridad] SIN LLAVE: el nodo no transmite hasta tenerla. Copia la del concentrador con: llave <32 digitos>");
    }
    return;
  }
  prefs.getBytes("llave", llaveMaestra, 16);
  uint8_t h[32];
  derivarLlave("pmk", nullptr, 0, h);
  memcpy(pmkDerivada, h, 16);
  derivarLlave("mac", nullptr, 0, llaveFirma);
  cifradoActivo = true;
  Serial.println("[Seguridad] Cifrado y firma de paquetes activos.");
}

int nibbleHex(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

// Guarda la llave pegada por consola (32 digitos hex)
bool guardarLlaveHex(const String& hex) {
  if (hex.length() != 32) return false;
  uint8_t k[16];
  for (int i = 0; i < 16; i++) {
    int a = nibbleHex(hex[2 * i]), b = nibbleHex(hex[2 * i + 1]);
    if (a < 0 || b < 0) return false;
    k[i] = (uint8_t)(a * 16 + b);
  }
  prefs.putBytes("llave", k, 16);
  return true;
}

uint8_t hubMac[6];
bool hubGuardado = false;

bool enlazado = false;
int  fallosSeguidos = 0;
unsigned long tUltimaBusqueda = 0;
unsigned long tUltimoLatido = 0;
bool registroPirEnviado = false;
int  rondasEmparejar = 0;

//se asume armado hasta que el concentrador diga lo contrario
bool armado = true;
// hubo movimiento con la casa "desarmada": falta confirmarlo
bool pirPendiente = false;
unsigned long tPirPendiente = 0;
volatile bool armadoRecibido = false;
volatile int8_t armadoValor = 1;
bool radioActiva = false;
int  canalHub = 0;
int  intentosSinBarrido = 0;
unsigned long intervaloBusqueda = INTERVALO_BUSQUEDA_MS;
bool hubo_envio = false;

unsigned long tRadioInicio = 0;
unsigned long msRadioListo = 0;
unsigned long sesionesMedidas = 0;
unsigned long acumActivoMs = 0;
unsigned long acumDormidoMs = 0;
int paquetesSesion = 0;

uint32_t secuencia = 0;
volatile uint32_t ultimaSecEnviada = 0;

//Resultado del ultimo envio: llega en el callback
volatile bool envioTerminado = false;
volatile bool envioOk = false;

volatile bool respuestaRecibida = false;
uint8_t macRespuesta[6];

#if EMPAREJADO_ECDH
// entrega de llave: el callback la guarda y buscarLlave la abre
ParEfimero parNodo;
PaqueteLlave entregaRx;
volatile bool esperandoLlave = false;
volatile bool entregaRecibida = false;
#endif

// la RAM se conserva al dormir: caben 64 eventos (~5.7 KB) mientras el concentrador no responde
const int CAP_COLA = 64;
PaqueteSensor cola[CAP_COLA];
int colaTam = 0;

String lineaSerie;

void IRAM_ATTR alDetectarPir() { pirPulso = true; }

String macATexto(const uint8_t* mac) {
  char t[18];
  snprintf(t, sizeof(t), "%02X:%02X:%02X:%02X:%02X:%02X", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
  return String(t);
}

// Los ids salen de la MAC del chip (c3-xxxxxx)
void armarIdentificadores() {
  uint8_t mac[6];
  esp_read_mac(mac, ESP_MAC_WIFI_STA);
  snprintf(macPropia, sizeof(macPropia), "%02X%02X%02X%02X%02X%02X", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);

  char corto[8];
  snprintf(corto, sizeof(corto), "%02x%02x%02x", mac[3], mac[4], mac[5]);
  snprintf(NODO_ID, sizeof(NODO_ID), "c3-%s", corto);
  snprintf(ID_PIR, sizeof(ID_PIR), "%s-pir", NODO_ID);
  for (int i = 0; i < NUM_ACTIVOS && i < MAX_CONTACTOS; i++) {
    snprintf(contactoId[i], sizeof(contactoId[i]), "%s-gpio%d", NODO_ID, PINES_CONTACTOS[i]);
  }
}

//la firma de este callback cambia segun la version del core
#if ESP_IDF_VERSION >= ESP_IDF_VERSION_VAL(5, 5, 0)
void alEnviar(const esp_now_send_info_t*, esp_now_send_status_t estado) {
#else
void alEnviar(const uint8_t*, esp_now_send_status_t estado) {
#endif
  envioOk = (estado == ESP_NOW_SEND_SUCCESS);
  envioTerminado = true;
}

// solo acepta paquetes firmados: armado o respuesta de emparejamiento
void procesarRecepcion(const uint8_t* mac, const uint8_t* datos, int largo) {
#if EMPAREJADO_ECDH
  // entrega de llave: solo se guarda si el C3 la esta esperando; buscarLlave la valida
  if (largo == (int)sizeof(PaqueteLlave)) {
    const PaqueteLlave* e = (const PaqueteLlave*)datos;
    if (esperandoLlave && !entregaRecibida && e->magia[0] == 'S' && e->magia[1] == 'L' &&
        e->tipo == TIPO_ENTREGA_LLAVE) {
      memcpy(&entregaRx, datos, sizeof(entregaRx));
      entregaRecibida = true;
    }
    return;
  }
#endif
  if (largo != (int)sizeof(PaqueteSensor)) return;
  const PaqueteSensor* p = (const PaqueteSensor*)datos;
  if (p->magia[0] != 'S' || p->magia[1] != 'R' || p->version != 1) return;
  if (!paqueteAutentico(p)) return;

  //El armado vale solo si viene del concentrador y contesta al ultimo envio
  if (p->tipo == TIPO_ARMADO) {
    if (hubGuardado && memcmp(mac, hubMac, 6) == 0 && strncmp(p->variable, macPropia, 12) == 0 &&
        p->secuencia == ultimaSecEnviada) {
      armadoValor = p->valor;
      armadoRecibido = true;
    }
    return;
  }

  if (hubGuardado) return;
  if (p->tipo != TIPO_RESPUESTA) return;
  if (strncmp(p->variable, macPropia, 12) != 0) return;
  if (p->secuencia != ultimaSecEnviada) return;
  memcpy(macRespuesta, mac, 6);
  respuestaRecibida = true;
}

#if ESP_IDF_VERSION >= ESP_IDF_VERSION_VAL(5, 0, 0)
void alRecibir(const esp_now_recv_info_t* info, const uint8_t* datos, int largo) {
  procesarRecepcion(info->src_addr, datos, largo);
}
#else
void alRecibir(const uint8_t* mac, const uint8_t* datos, int largo) {
  procesarRecepcion(mac, datos, largo);
}
#endif

// Registra al concentrador como par cifrado (misma LMK que deriva el)
bool registrarHub() {
  if (esp_now_is_peer_exist(hubMac)) esp_now_del_peer(hubMac);
  esp_now_peer_info_t par = {};
  memcpy(par.peer_addr, hubMac, 6);
  par.channel = 0;
  par.ifidx = WIFI_IF_STA;
  par.encrypt = cifradoActivo;
  if (cifradoActivo) {
    uint8_t propia[6];
    esp_read_mac(propia, ESP_MAC_WIFI_STA);
    lmkDeNodo(propia, par.lmk);
  }
  return esp_now_add_peer(&par) == ESP_OK;
}

//enciende Wi-Fi en modo STA, ESP-NOW y el par de broadcast
bool iniciarEspNow() {
  WiFi.persistent(false);
  WiFi.mode(WIFI_STA);
  WiFi.disconnect();
  if (POTENCIA_TX_CUARTOS_DBM > 0) esp_wifi_set_max_tx_power(POTENCIA_TX_CUARTOS_DBM);

  if (esp_now_init() != ESP_OK) {
    Serial.println("[ESP-NOW] No se pudo iniciar.");
    return false;
  }
  if (cifradoActivo) esp_now_set_pmk(pmkDerivada);
  esp_now_register_send_cb(alEnviar);
  esp_now_register_recv_cb(alRecibir);

  esp_now_peer_info_t bc = {};
  memcpy(bc.peer_addr, MAC_BROADCAST, 6);
  bc.channel = 0;
  bc.ifidx = WIFI_IF_STA;
  bc.encrypt = false;
  esp_now_add_peer(&bc);

  if (hubGuardado && !registrarHub()) {
    Serial.println("[ESP-NOW] No se pudo registrar al concentrador.");
    return false;
  }
  return true;
}

// arma un paquete nuevo con su numero de secuencia
void llenarPaquete(PaqueteSensor &p, uint8_t tipo, const char* sensorId,
                   const char* variable, const char* zona, int valor) {
  memset(&p, 0, sizeof(p));
  p.magia[0] = 'S';
  p.magia[1] = 'R';
  p.version = 1;
  p.tipo = tipo;
  p.secuencia = ++secuencia;
  strncpy(p.nodoId, NODO_ID, sizeof(p.nodoId) - 1);
  strncpy(p.sensorId, sensorId, sizeof(p.sensorId) - 1);
  strncpy(p.variable, variable, sizeof(p.variable) - 1);
  strncpy(p.zona, zona, sizeof(p.zona) - 1);
  p.valor = (int8_t)valor;
}

//Envia y espera la confirmacion; tambien prueba que el canal sea el correcto
bool enviarUnaVez(const PaqueteSensor &p) {
  // Falla cerrado: nunca transmite sin cifrar
  if (USAR_CIFRADO && !cifradoActivo) return false;
  envioTerminado = false;
  envioOk = false;
  PaqueteSensor f = p;
  firmarPaquete(&f);
  ultimaSecEnviada = f.secuencia;
  if (esp_now_send(hubMac, (const uint8_t*)&f, sizeof(f)) != ESP_OK) return false;
  unsigned long t0 = millis();
  while (!envioTerminado && millis() - t0 < ESPERA_CONFIRMACION_MS) delay(1);
  return envioTerminado && envioOk;
}

//con el concentrador ya conocido, prueba los canales 1 a 13
// saluda al concentrador en un canal; true si contesta
bool probarCanal(int c) {
  esp_wifi_set_channel(c, WIFI_SECOND_CHAN_NONE);
  delay(5);
  PaqueteSensor hola;
  llenarPaquete(hola, TIPO_HOLA, "-", "-", "-", 0);
  for (int i = 0; i < 2; i++) {
    if (enviarUnaVez(hola)) {
      Serial.print("[Enlace] Concentrador encontrado en el canal ");
      Serial.println(c);
      canalHub = c;
      intentosSinBarrido = 0;
      return true;
    }
  }
  return false;
}

// primero el ultimo canal conocido (barato); si el concentrador esta apagado, barrer los 13 gasta radio en vano
bool buscarCanal() {
  Serial.println("[Enlace] Buscando el canal del concentrador.");
  if (canalHub > 0) {
    if (probarCanal(canalHub)) return true;
    if (++intentosSinBarrido < (colaTam > 0 ? INTENTOS_ENTRE_BARRIDOS_CON_EVENTOS : INTENTOS_ENTRE_BARRIDOS)) {
      Serial.print("[Enlace] Sin respuesta en el canal ");
      Serial.print(canalHub);
      Serial.println(". Se reintenta.");
      return false;
    }
  }
  intentosSinBarrido = 0;
  for (int c = 1; c <= 13; c++) {
    if (probarCanal(c)) return true;
  }
  Serial.println("[Enlace] Sin respuesta del concentrador. Se reintenta.");
  return false;
}

// sin llave: la pide por broadcast en cada canal; el concentrador solo la entrega con su ventana abierta
bool buscarLlave() {
#if EMPAREJADO_ECDH
  static int rondas = 0;
  if (rondas++ % 5 == 0) {
    Serial.println("[Llave] Sin llave: se pide al concentrador. Enciendelo o manten BOOT 3 s en el.");
  }
  if (!parNodo.listo) {
    Serial.println("[Llave] Generando claves temporales...");
    if (!empGenerarPar(parNodo)) {
      Serial.println("[Llave] No se pudieron generar las claves.");
      return false;
    }
  }
  uint8_t mac[6];
  esp_read_mac(mac, ESP_MAC_WIFI_STA);
  PaqueteLlave req;
  empArmarPeticion(parNodo, mac, req);
  for (int c = 1; c <= 13; c++) {
    esp_wifi_set_channel(c, WIFI_SECOND_CHAN_NONE);
    delay(5);
    entregaRecibida = false;
    esperandoLlave = true;
    esp_now_send(MAC_BROADCAST, (const uint8_t*)&req, sizeof(req));
    unsigned long t0 = millis();
    while (!entregaRecibida && millis() - t0 < ESPERA_LLAVE_MS) delay(1);
    if (!entregaRecibida) continue;
    esperandoLlave = false;
    PaqueteLlave copia = entregaRx;
    entregaRecibida = false;
    uint8_t llave[16];
    if (empAbrir(parNodo, mac, copia, llave)) {
      prefs.putBytes("llave", llave, 16);
      empBorrar(llave, sizeof(llave));
      Serial.print("[Llave] Recibida del concentrador (canal ");
      Serial.print(c);
      Serial.println("). Reiniciando para emparejar.");
      delay(300);
      ESP.restart();
      return true;
    }
    Serial.println("[Llave] Respuesta no valida: se ignora.");
  }
  esperandoLlave = false;
  return false;
#else
  Serial.println("[Llave] Este firmware no trae ECDH: copia la llave con: llave <32 digitos>");
  return false;
#endif
}

// sin concentrador guardado: pide enlazarse por broadcast en cada canal
bool buscarEmparejamiento() {
  if (rondasEmparejar++ % 10 == 0) {
    Serial.println("[Emparejar] Buscando un concentrador. Manten BOOT 3 s en el suyo (o escribe emparejar).");
  }
  PaqueteSensor req;
  respuestaRecibida = false;
  for (int c = 1; c <= 13; c++) {
    esp_wifi_set_channel(c, WIFI_SECOND_CHAN_NONE);
    delay(5);
    llenarPaquete(req, TIPO_EMPAREJAR, "-", "-", "-", 0);
    if (USAR_CIFRADO && !cifradoActivo) return false;
    firmarPaquete(&req);
    ultimaSecEnviada = req.secuencia;
    esp_now_send(MAC_BROADCAST, (const uint8_t*)&req, sizeof(req));
    unsigned long t0 = millis();
    while (!respuestaRecibida && millis() - t0 < ESPERA_RESPUESTA_MS) delay(1);
    if (respuestaRecibida) { canalHub = c; return true; }
  }
  return false;
}

//Enciende la radio solo cuando hay algo que transmitir
bool radioEncender() {
  if (radioActiva) return true;
  tRadioInicio = millis();
  paquetesSesion = 0;
  if (!iniciarEspNow()) return false;
  if (canalHub > 0) esp_wifi_set_channel(canalHub, WIFI_SECOND_CHAN_NONE);
  radioActiva = true;
  msRadioListo = millis() - tRadioInicio;
  return true;
}

// Apaga la radio entre eventos para ahorrar bateria
void radioApagar() {
  if (!radioActiva) return;
  esp_now_deinit();
  WiFi.mode(WIFI_OFF);
  radioActiva = false;

  if (MODO_MEDICION) {
    unsigned long dur = millis() - tRadioInicio;
    sesionesMedidas++;
    acumActivoMs += dur;
    unsigned long total = acumActivoMs + acumDormidoMs;
    float prom = total ? (acumActivoMs * I_ACTIVO_MA + acumDormidoMs * I_DORMIDO_MA) / total : 0;
    Serial.printf("[Medicion] sesion %lu: radio lista en %lu ms, paquetes %d, sesion total %lu ms\n",
                  sesionesMedidas, msRadioListo, paquetesSesion, dur);
    Serial.printf("[Medicion] despierto %.2f %% del tiempo, consumo promedio estimado %.3f mA\n",
                  total ? 100.0 * acumActivoMs / total : 0.0, prom);
  }
}

//actualiza si la casa esta armada con lo que dijo el concentrador
void aplicarArmado() {
  if (!armadoRecibido) return;
  armadoRecibido = false;
  bool nuevo = (armadoValor != 0);
  if (nuevo != armado) {
    armado = nuevo;
    Serial.print("[Armado] La casa esta ");
    Serial.println(armado ? "ARMADA: se vigila el movimiento." : "DESARMADA: se ignora el movimiento.");
  }
}

// tras transmitir, el concentrador contesta en pocos milisegundos
void esperarArmado() {
  if (!hubo_envio) return;
  hubo_envio = false;
  if (!USA_PIR) return;
  unsigned long t0 = millis();
  while (!armadoRecibido && millis() - t0 < ESPERA_ARMADO_MS) delay(1);
  aplicarArmado();
}

void encolar(const PaqueteSensor &p);

//Movimiento con la casa "desarmada": se confirma con el concentrador
void resolverPirPendiente() {
  if (!pirPendiente) return;
  bool decidido = false;
  if (radioActiva && enlazado) {
    PaqueteSensor h;
    llenarPaquete(h, TIPO_HOLA, "-", "-", "-", 0);
    for (int i = 0; i < REINTENTOS_ENVIO && !decidido; i++) {
      armadoRecibido = false;
      if (!enviarUnaVez(h)) continue;
      unsigned long t0 = millis();
      while (!armadoRecibido && millis() - t0 < ESPERA_ARMADO_MS) delay(1);
      if (armadoRecibido) { aplicarArmado(); decidido = true; }
    }
  }
  if (!decidido && millis() - tPirPendiente < PIR_VERIFICA_TIMEOUT_MS) return;

  pirPendiente = false;
  if (!decidido) {
    armado = true;
    Serial.println("[PIR] Sin respuesta del concentrador: se asume ARMADO.");
  }
  if (armado) {
    Serial.println("[PIR] La casa esta ARMADA: se registra el movimiento.");
    PaqueteSensor p;
    llenarPaquete(p, TIPO_EVENTO, ID_PIR, "movimiento", ZONA, 1);
    encolar(p);
  } else {
    Serial.println("[PIR] Confirmado: la casa esta DESARMADA. Movimiento ignorado.");
  }
}

// Suspension ligera con la radio apagada; despierta por contacto, PIR o temporizador
void dormir(unsigned long ms, bool vigilarPir) {
  esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_ALL);
  for (int i = 0; i < NUM_ACTIVOS && i < MAX_CONTACTOS; i++) {
    //espera el nivel contrario al actual, asi despierta al abrir y al cerrar
    gpio_wakeup_enable((gpio_num_t)PINES_CONTACTOS[i],
                       contactoEstable[i] == HIGH ? GPIO_INTR_LOW_LEVEL : GPIO_INTR_HIGH_LEVEL);
  }
  if (vigilarPir) gpio_wakeup_enable((gpio_num_t)PIN_PIR, GPIO_INTR_HIGH_LEVEL);
  esp_sleep_enable_gpio_wakeup();
  esp_sleep_enable_timer_wakeup(ms * 1000ULL);
  if (Serial) Serial.flush();
  esp_light_sleep_start();
  for (int i = 0; i < NUM_ACTIVOS && i < MAX_CONTACTOS; i++) gpio_wakeup_disable((gpio_num_t)PINES_CONTACTOS[i]);
  gpio_wakeup_disable((gpio_num_t)PIN_PIR);
}

// guarda la MAC del concentrador en flash
void guardarHub() {
  memcpy(hubMac, macRespuesta, 6);
  prefs.putBytes("hub", hubMac, 6);
  hubGuardado = true;
  registrarHub();
  Serial.print("[Emparejar] Enlazado con el concentrador ");
  Serial.println(macATexto(hubMac));
}

//Cola de 16 eventos en RAM; si se llena, se descarta el mas antiguo
void encolar(const PaqueteSensor &p) {
  if (colaTam >= CAP_COLA) {

    for (int i = 1; i < CAP_COLA; i++) cola[i - 1] = cola[i];
    colaTam = CAP_COLA - 1;
    Serial.println("[Cola] Llena. Se descarta el evento mas antiguo.");
  }
  cola[colaTam++] = p;
}

// Envia en orden; tras 3 fallos seguidos vuelve a buscar el canal
void vaciarCola() {
  while (colaTam > 0 && enlazado) {
    bool ok = false;
    for (int i = 0; i < REINTENTOS_ENVIO && !ok; i++) ok = enviarUnaVez(cola[0]);

    if (!ok) {
      if (++fallosSeguidos >= FALLOS_PARA_REBUSCAR) {
        Serial.println("[Enlace] Se perdio el enlace. Se buscara de nuevo el canal.");
        enlazado = false;
        registroPirEnviado = false;
      }
      return;
    }

    fallosSeguidos = 0;
    hubo_envio = true;
    paquetesSesion++;

    tUltimoLatido = millis() ? millis() : 1;
    Serial.print("[Envio] ");
    Serial.print(cola[0].tipo == TIPO_EVENTO ? "evento " : "estado ");
    Serial.print(cola[0].sensorId);
    Serial.print(" valor=");
    Serial.print(cola[0].valor);
    Serial.print(" (en cola: ");
    Serial.print(colaTam - 1);
    Serial.println(")");
    for (int i = 1; i < colaTam; i++) cola[i - 1] = cola[i];
    colaTam--;
  }
}

void mostrarEstado() {
  Serial.println("---------- Estado ----------");
  Serial.print("Nodo:         "); Serial.println(NODO_ID);
  Serial.print("MAC:          ");
  uint8_t mac[6];
  esp_read_mac(mac, ESP_MAC_WIFI_STA);
  Serial.println(macATexto(mac));
  Serial.print("Concentrador: ");
  Serial.println(hubGuardado ? macATexto(hubMac) : String("sin emparejar"));
  Serial.print("Enlace:       "); Serial.println(enlazado ? "activo" : "buscando");
  Serial.print("Cifrado:      "); Serial.println(cifradoActivo ? "activo (llave guardada)" : "INACTIVO (sin llave)");
  Serial.print("En cola:      "); Serial.println(colaTam);
  Serial.println("----------------------------");
}

//comandos del Monitor Serie
void ejecutarComando(String linea) {
  linea.trim();
  linea.toLowerCase();
  if (linea.length() == 0) return;

  if (linea == "ver") {
    mostrarEstado();
  } else if (linea == "olvidar" || linea == "emparejar") {
    if (hubGuardado && esp_now_is_peer_exist(hubMac)) esp_now_del_peer(hubMac);
    prefs.remove("hub");
    hubGuardado = false;
    enlazado = false;
    rondasEmparejar = 0;
    Serial.println("Concentrador olvidado. Escribe emparejar en el concentrador.");
  } else if (linea.startsWith("llave")) {
    String a = linea.substring(5);
    a.trim();
    if (a == "borrar") {
      prefs.remove("llave");
      Serial.println("Llave borrada. Reiniciando (quedara sin cifrar).");
      delay(300);
      ESP.restart();
    } else if (guardarLlaveHex(a)) {
      Serial.println("Llave guardada. Reiniciando.");
      delay(300);
      ESP.restart();
    } else {
      Serial.println("Uso: llave 32_digitos_hex (la que muestra el concentrador) | llave borrar");
    }
  } else if (linea == "fabrica") {
    prefs.remove("hub");
    prefs.remove("llave");
    Serial.println("Concentrador y llave borrados. Reiniciando: se enlazara de nuevo solo.");
    delay(300);
    ESP.restart();
  } else if (linea == "reiniciar") {
    ESP.restart();
  } else if (linea == "ayuda" || linea == "help" || linea == "?") {
    Serial.println("Comandos: ver, olvidar (volver a emparejar), llave, fabrica (borra concentrador y llave), reiniciar");
  } else {
    Serial.println("Comando no reconocido. Escribe ayuda.");
  }
}

void atenderConsola() {
  while (Serial.available()) {
    char c = Serial.read();
    if (c == '\r') continue;
    if (c == '\n') {
      String l = lineaSerie;
      lineaSerie = "";
      ejecutarComando(l);
    } else if (lineaSerie.length() < 100) {
      lineaSerie += c;
    }
  }
}

void indicarLed(bool encendido) {
  if (PIN_LED >= 0) digitalWrite(PIN_LED, encendido ? HIGH : LOW);
}

// arranque: pines, identificadores, llave y ESP-NOW
void setup() {

  //80 MHz bastan para ESP-NOW y gastan menos
  if (USAR_SUENO) setCpuFrequencyMhz(80);
  Serial.begin(115200);
  delay(300);

  for (int i = 0; i < NUM_ACTIVOS && i < MAX_CONTACTOS; i++) {
    pinMode(PINES_CONTACTOS[i], PULLUP_EXTERNO ? INPUT : INPUT_PULLUP);
  }

  if (USA_PIR) pinMode(PIN_PIR, INPUT);
  else if (!USA_CONTACTOS) pinMode(PIN_PIR, INPUT_PULLDOWN);
  if (PIN_LED >= 0) pinMode(PIN_LED, OUTPUT);

  for (int i = 0; i < NUM_ACTIVOS && i < MAX_CONTACTOS; i++) {
    contactoEstable[i] = digitalRead(PINES_CONTACTOS[i]);
    contactoPrevio[i] = contactoEstable[i];
    tCambioContacto[i] = 0;
  }

  armarIdentificadores();

  prefs.begin("nodo", false);
  if (prefs.getBytesLength("hub") == 6) {
    prefs.getBytes("hub", hubMac, 6);
    hubGuardado = true;
  }

  uint32_t arranques = prefs.getUInt("arranques", 0) + 1;
  prefs.putUInt("arranques", arranques);
  // La secuencia nunca retrocede: los 12 bits altos cuentan los arranques (anti-replay)
  secuencia = (arranques & 0xFFF) << 20;

  cargarLlave();

  Serial.println();
  Serial.println("==========================================");
  Serial.println(" Nodo periferico ESP32-C3");
  Serial.print(" Nodo: "); Serial.println(NODO_ID);
  for (int i = 0; i < NUM_ACTIVOS && i < MAX_CONTACTOS; i++) {
    Serial.print(" Contacto "); Serial.print(contactoId[i]);
    Serial.print(": GPIO "); Serial.println(PINES_CONTACTOS[i]);
  }
  if (USA_PIR) { Serial.print(" PIR "); Serial.print(ID_PIR); Serial.print(": GPIO "); Serial.println(PIN_PIR); }
  Serial.println("==========================================");

  if (!iniciarEspNow()) {
    Serial.println("Reiniciando en 5 s.");
    delay(5000);
    ESP.restart();
  }
  radioActiva = true;
  Serial.print("[MAC] Esta placa: ");
  uint8_t mac[6];
  esp_read_mac(mac, ESP_MAC_WIFI_STA);
  Serial.println(macATexto(mac));
  Serial.println(hubGuardado ? "[Emparejar] Concentrador guardado: " + macATexto(hubMac)
                             : String("[Emparejar] Sin concentrador: se busca solo. Enciende el concentrador (o manten BOOT 3 s en el)."));

  Serial.print("[PIR] Estabilizando el sensor durante ");
  Serial.print(PIR_ESTABILIZACION_MS / 1000);
  Serial.println(" s. Sus lecturas se ignoran hasta entonces.");
}

// Con concentrador guardado duerme siempre; sin el, busca despierto unos minutos y luego tambien duerme
bool puedeDormir(unsigned long ahora) {
  return USAR_SUENO && (hubGuardado || ahora >= BUSQUEDA_ACTIVA_SIN_PAREJA_MS);
}

//ciclo: leer sensor, mantener el enlace, enviar la cola y dormir
void loop() {
  unsigned long ahora = millis();
  atenderConsola();

  for (int i = 0; i < NUM_ACTIVOS && i < MAX_CONTACTOS; i++) {
    int lectura = digitalRead(PINES_CONTACTOS[i]);
    if (lectura != contactoPrevio[i]) {
      tCambioContacto[i] = ahora;
      contactoPrevio[i] = lectura;
    }
    // filtro de rebote: el cambio vale si se mantiene 50 ms
    if ((ahora - tCambioContacto[i]) > DEBOUNCE_MS && lectura != contactoEstable[i]) {
      contactoEstable[i] = lectura;
      //Abierto = 1 (el iman se separo)
      int valor = (lectura == HIGH) ? 1 : 0;
      Serial.print("[Contacto] ");
      Serial.print(contactoId[i]);
      Serial.println(valor ? " ABIERTO" : " CERRADO");
      PaqueteSensor p;
      llenarPaquete(p, TIPO_EVENTO, contactoId[i], "estado_puerta", ZONA, valor);
      encolar(p);
    }
  }

  if (!USA_PIR) {

  } else if (!pirListo) {
    if (ahora >= PIR_ESTABILIZACION_MS) {
      pirListo = true;
      pirPulso = false;
      pirPrevio = digitalRead(PIN_PIR);

      if (!USAR_SUENO) attachInterrupt(digitalPinToInterrupt(PIN_PIR), alDetectarPir, RISING);
      Serial.print("[PIR] Listo en GPIO ");
      Serial.print(PIN_PIR);
      Serial.print(". Lectura inicial: ");
      Serial.println(pirPrevio);
    }
  } else {

    int lp = digitalRead(PIN_PIR);
    if (lp == HIGH && pirPrevio == LOW) pirPulso = true;
    pirPrevio = lp;

    if (pirPulso) {
      pirPulso = false;
      Serial.println("[PIR] Pulso detectado");
      if (!armado && !PIR_VERIFICA_ARMADO) {
        Serial.println("   Ignorado: la casa esta desarmada.");
      } else if (!armado) {
        if (!pirPendiente && (tUltimoPir == 0 || ahora - tUltimoPir > BLOQUEO_PIR_MS)) {
          tUltimoPir = ahora;
          pirPendiente = true;
          tPirPendiente = ahora;
          Serial.println("   El nodo cree la casa desarmada: se confirma con el concentrador.");
        }
      } else if (tUltimoPir == 0 || ahora - tUltimoPir > BLOQUEO_PIR_MS) {
        tUltimoPir = ahora;
        PaqueteSensor p;
        llenarPaquete(p, TIPO_EVENTO, ID_PIR, "movimiento", ZONA, 1);
        encolar(p);
      } else {
        Serial.println("   Ignorado por el bloqueo entre eventos de movimiento.");
      }
    }
  }

  // Con sueno, la radio solo se enciende si hay algo que hacer
  bool tocaLatido = hubGuardado && enlazado && (tUltimoLatido == 0 || ahora - tUltimoLatido >= INTERVALO_LATIDO_MS);
  if (!enlazado && hubGuardado && colaTam > 0 && intervaloBusqueda > BUSQUEDA_MAX_CON_EVENTOS_MS) {
    intervaloBusqueda = BUSQUEDA_MAX_CON_EVENTOS_MS;
  }
  bool tocaBuscar = !enlazado && ahora - tUltimaBusqueda >= intervaloBusqueda;
  if (puedeDormir(ahora) && !radioActiva && (colaTam > 0 || tocaLatido || tocaBuscar || pirPendiente)) {
    if (!radioEncender()) delay(1000);
  }
  aplicarArmado();

  if (radioActiva && tocaBuscar) {
    tUltimaBusqueda = ahora;
    if (!hubGuardado) {
      if (RECIBIR_LLAVE_AUTOMATICA && USAR_CIFRADO && !cifradoActivo) {
        buscarLlave();   // si la recibe, la guarda y reinicia
        intervaloBusqueda = min(intervaloBusqueda * 2, BUSQUEDA_MAX_SIN_PAREJA_MS);
      } else if (buscarEmparejamiento()) {
        guardarHub();
        enlazado = true;
        intervaloBusqueda = INTERVALO_BUSQUEDA_MS;
      } else {
        intervaloBusqueda = min(intervaloBusqueda * 2, BUSQUEDA_MAX_SIN_PAREJA_MS);
      }
    } else {
      enlazado = buscarCanal();

      if (enlazado) {
        intervaloBusqueda = INTERVALO_BUSQUEDA_MS;
        if (colaTam > 0) {
          Serial.print("[Cola] Enlace recuperado: se envian los ");
          Serial.print(colaTam);
          Serial.println(" eventos que esperaban.");
        }
      } else {
        unsigned long tope = colaTam > 0 ? BUSQUEDA_MAX_CON_EVENTOS_MS : BUSQUEDA_MAX_MS;
        intervaloBusqueda = min(intervaloBusqueda * 2, tope);
        if (colaTam > 0) {
          Serial.print("[Cola] ");
          Serial.print(colaTam);
          Serial.print(" eventos esperan al concentrador. Proximo intento en ");
          Serial.print(intervaloBusqueda / 1000);
          Serial.println(" s.");
        }
      }
    }
    fallosSeguidos = 0;
    if (enlazado) tUltimoLatido = 0;
  }

  //latido: reporta el estado y corrige eventos perdidos
  if (radioActiva && enlazado && (tUltimoLatido == 0 || ahora - tUltimoLatido >= INTERVALO_LATIDO_MS)) {
    tUltimoLatido = ahora ? ahora : 1;
    PaqueteSensor p;
    for (int i = 0; i < NUM_ACTIVOS && i < MAX_CONTACTOS; i++) {
      llenarPaquete(p, TIPO_ESTADO, contactoId[i], "estado_puerta", ZONA,
                    contactoEstable[i] == HIGH ? 1 : 0);
      encolar(p);
    }
    if (!registroPirEnviado && pirListo) {
      llenarPaquete(p, TIPO_ESTADO, ID_PIR, "movimiento", ZONA, 0);
      encolar(p);
      registroPirEnviado = true;
    }
  }

  if (radioActiva) vaciarCola();
  esperarArmado();
  resolverPirPendiente();

  if (!puedeDormir(ahora) || ahora < VENTANA_CONSOLA_MS) {
    indicarLed(enlazado);
    delay(5);
    return;
  }

  // no duerme mientras haya algo por resolver
  // con eventos en cola solo se queda despierto si puede enviarlos; sin enlace duerme hasta el siguiente intento
  bool pendiente = (colaTam > 0 && enlazado) || pirPendiente || Serial.available();
  for (int i = 0; i < NUM_ACTIVOS && i < MAX_CONTACTOS; i++) {
    if (digitalRead(PINES_CONTACTOS[i]) != contactoEstable[i]) pendiente = true;
  }
  if (pendiente) { delay(5); return; }

  ahora = millis();
  //Duerme como maximo hasta el siguiente latido o intento de busqueda
  unsigned long limite;
  if (enlazado) {
    unsigned long t = ahora - tUltimoLatido;
    limite = t >= INTERVALO_LATIDO_MS ? 100 : INTERVALO_LATIDO_MS - t;
  } else {
    unsigned long t = ahora - tUltimaBusqueda;
    limite = t >= intervaloBusqueda ? 100 : intervaloBusqueda - t;
  }
  if (USA_PIR && !pirListo) {
    unsigned long resto = ahora >= PIR_ESTABILIZACION_MS ? 100 : PIR_ESTABILIZACION_MS - ahora;
    if (resto < limite) limite = resto;
  }

  // El PIR solo despierta al nodo si esta en reposo y la casa esta armada
  bool vigilarPir = false;
  if (USA_PIR && pirListo && (armado || PIR_VERIFICA_ARMADO)) {
    bool libre = digitalRead(PIN_PIR) == LOW && (tUltimoPir == 0 || ahora - tUltimoPir > BLOQUEO_PIR_MS);
    if (libre) vigilarPir = true;
    else if (limite > 300) limite = 300;
  }

  radioApagar();
  indicarLed(false);
  if (MODO_MEDICION) {

    unsigned long espera = limite > 2000 ? 2000 : limite;
    delay(espera);
    acumDormidoMs += espera;
  } else {
    dormir(limite, vigilarPir);
  }
}
