// Concentrador (ESP32 DevKit): la unica placa con Wi-Fi; recibe por ESP-NOW los eventos de los C3
//decide si suena la sirena y avisa al backend; la alarma suena aunque no haya Internet
// se configura por Monitor Serie (115200): wifi, clave, token, servidor, emparejar; todo queda en flash
//Libreria necesaria: ArduinoJson 7.x
#include <WiFi.h>
#include <HTTPClient.h>
#include <WiFiClientSecure.h>
#include <Preferences.h>
#include <time.h>
#include "raiz_tls.h"
#include "cola_flash.h"
#include "pausa_red.h"
#include "emparejado.h"
#include <ArduinoJson.h>
#include <esp_now.h>
#include <mbedtls/md.h>
#include <mbedtls/sha256.h>
#include <esp_idf_version.h>
#if ESP_IDF_VERSION >= ESP_IDF_VERSION_VAL(5, 0, 0)
#include <esp_mac.h>
#else
#include <esp_system.h>
#endif

// Valores por omision: solo valen si no hay nada guardado (HTTPS por defecto)
const char* BACKEND_POR_DEFECTO  = "https://sentinelhome.ddns.net";
const char* VIVIENDA_POR_DEFECTO = "casa-001";
const char* NODO_ID = "hub-01";

//opcional: leer tambien sensores conectados directo a este concentrador
const bool USAR_SENSORES_LOCALES = false;

// valida el certificado del servidor; false solo para diagnostico
const bool HTTPS_VERIFICAR = true;

//Debe coincidir con los C3; sin llave se genera una al arrancar
const bool USAR_CIFRADO = true;

// Salida de la sirena (buzzer o relevador) y LED de estado
const int PIN_SALIDA = 4;
const int PIN_LED_ESTADO = 2;

// Boton BOOT del DevKit: mantenido 3 s abre la ventana de emparejar
const int PIN_BOTON_EMPAREJAR = 0;
const unsigned long BOTON_LARGO_MS = 3000;

// true: con la ventana abierta, el concentrador le entrega la llave a cada C3 nuevo
// false: la llave se copia a mano en cada C3 con el comando llave
const bool ENTREGAR_LLAVE_AUTOMATICA = true;

//contacto MC-38 local: pin a GND con pull-up interno
struct Contacto {
  const char* sensorId;
  const char* zona;
  int pin;
  int estable;
  int previa;
  unsigned long tCambio;
};

Contacto contactos[] = {
  { "sensor-puerta-01", "entrada", 4, HIGH, HIGH, 0 },
};
const int NUM_CONTACTOS = USAR_SENSORES_LOCALES ? (int)(sizeof(contactos) / sizeof(contactos[0])) : 0;

// sensor de movimiento AM312 local
struct Pir {
  const char* sensorId;
  const char* zona;
  int pin;
  volatile bool pulso;
  unsigned long tUltimo;
  int previa;
};

Pir pirs[] = {
  { "pir-sala-01", "sala", 18, false, 0 },
};
const int NUM_PIRS = USAR_SENSORES_LOCALES ? (int)(sizeof(pirs) / sizeof(pirs[0])) : 0;

//Protocolo ESP-NOW (igual que en nodo_c3.ino)
const uint8_t TIPO_EVENTO    = 1;
const uint8_t TIPO_ESTADO    = 2;
const uint8_t TIPO_HOLA      = 3;
const uint8_t TIPO_EMPAREJAR = 4;
const uint8_t TIPO_RESPUESTA = 5;
const uint8_t TIPO_ARMADO    = 6;

// Paquete de tamano fijo; tag = firma HMAC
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

struct OrigenRemoto { uint8_t mac[6]; uint32_t ultimaSecuencia; bool usado; };
struct EstadoRemoto { char sensorId[24]; int valor; bool usado; };

const int MAX_NODOS = 6;
const int MAX_SENSORES_NODO = 6;
struct SensorVisto { char sensorId[24]; char variable[16]; char zona[16]; };
//nodos y sensores escuchados; se reportan al backend en el latido
struct NodoVisto {
  bool usado;
  char nodoId[16];
  unsigned long ultimoMs;
  int rssi;
  int numSensores;
  SensorVisto sensores[MAX_SENSORES_NODO];
};

const uint8_t MAC_BROADCAST[6] = { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };

Preferences prefs;

const size_t LARGO_TAG = 8;
// una llave por instalacion (flash); de ella salen PMK, LMK y firma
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

// LMK propia de cada nodo
void lmkDeNodo(const uint8_t* macNodo, uint8_t* lmk16) {
  uint8_t h[32];
  derivarLlave("lmk", macNodo, 6, h);
  memcpy(lmk16, h, 16);
}

//HMAC-SHA256 recortado a 8 bytes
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

// compara la firma en tiempo constante
bool paqueteAutentico(const PaqueteSensor* p) {
  if (!cifradoActivo) return true;
  uint8_t esperado[8];
  if (!hmacPaquete(p, esperado)) return false;
  uint8_t d = 0;
  for (size_t i = 0; i < LARGO_TAG; i++) d |= esperado[i] ^ p->tag[i];
  return d == 0;
}

String llaveComoHex();

//Sin llave genera una aleatoria: falla cerrado, nunca opera sin cifrar
void cargarLlave() {
  cifradoActivo = false;
  if (!USAR_CIFRADO) {
    Serial.println("[Seguridad] Cifrado desactivado en el codigo (USAR_CIFRADO).");
    return;
  }
  if (prefs.getBytesLength("llave") != 16) {

    uint8_t nueva[16];
    esp_fill_random(nueva, 16);
    prefs.putBytes("llave", nueva, 16);
    Serial.println("[Seguridad] No habia llave: se genero una nueva. Los C3 la reciben solos al emparejar (o copiala con: llave <32 digitos>).");
    Serial.print("[Seguridad] Llave: ");
    Serial.println(llaveComoHex());
    Serial.println("[Seguridad] (Puedes volver a verla con: llave mostrar)");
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

String llaveComoHex() {
  uint8_t k[16];
  if (prefs.getBytes("llave", k, 16) != 16) return String("");
  char t[33];
  for (int i = 0; i < 16; i++) snprintf(t + 2 * i, 3, "%02x", k[i]);
  return String(t);
}
String cfgSsid, cfgClave, cfgToken, cfgServidor, cfgVivienda;

// Estado de armado y modo silencioso; se restauran de flash al arrancar
bool sistemaArmado   = false;
bool armadoConocido  = false;
bool modoSilencioso  = false;
bool armadoGuardado  = false;
bool silencioGuardado = false;

const int MAX_PAREADOS = 6;
//mACs de los C3 emparejados (se guardan en flash)
uint8_t pareados[MAX_PAREADOS][6];
int numPareados = 0;

int indicePareado(const uint8_t* mac) {
  for (int i = 0; i < numPareados; i++) {
    if (memcmp(pareados[i], mac, 6) == 0) return i;
  }
  return -1;
}

bool macPermitida(const uint8_t* mac) {
  return indicePareado(mac) >= 0;
}

String macATexto(const uint8_t* mac) {
  char t[18];
  snprintf(t, sizeof(t), "%02X:%02X:%02X:%02X:%02X:%02X", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
  return String(t);
}

// lee la configuracion y el ultimo estado de armado
void cargarConfig() {
  prefs.begin("seguridad", false);
  cfgSsid     = prefs.getString("ssid", "");
  cfgClave    = prefs.getString("clave", "");
  cfgToken    = prefs.getString("token", "");
  cfgServidor = prefs.getString("servidor", BACKEND_POR_DEFECTO);
  cfgVivienda = prefs.getString("vivienda", VIVIENDA_POR_DEFECTO);

  armadoConocido  = prefs.isKey("armado");
  sistemaArmado   = prefs.getBool("armado", false);
  modoSilencioso  = prefs.getBool("silencio", false);
  armadoGuardado  = sistemaArmado;
  silencioGuardado = modoSilencioso;

  size_t bytes = prefs.getBytesLength("nodos");
  if (bytes > MAX_PAREADOS * 6) bytes = MAX_PAREADOS * 6;
  if (bytes >= 6) {
    prefs.getBytes("nodos", pareados, bytes);
    numPareados = bytes / 6;
  }
}

void guardarNodos() {
  if (numPareados == 0) prefs.remove("nodos");
  else prefs.putBytes("nodos", pareados, numPareados * 6);
}

const unsigned long DEBOUNCE_MS = 50;
const unsigned long BLOQUEO_PIR_MS = 8000;
const unsigned long PIR_ESTABILIZACION_MS = 45000;
const unsigned long INTERVALO_ESTADO_MS = 1000;
const unsigned long TIMEOUT_HTTP_MS = 5000;
// con el router vivo pero sin Internet, cada peticion espera su limite: tras un fallo se pausan unos segundos
const int  TIMEOUT_CONEXION_MS = 2500;
const unsigned long PAUSA_SIN_INTERNET_MS = 15000;
const unsigned long INTERVALO_RECONEXION_MS = 10000;
const unsigned long DURACION_EMPAREJAR_MS = 120000;
// sin nodos guardados, la ventana se abre sola al encender
const unsigned long DURACION_EMPAREJAR_INICIAL_MS = 600000;
const int  MAX_REINTENTOS   = 3;
const int  CAPACIDAD_BUFFER = 20;
const int  MAX_ENVIOS_POR_PASADA = 5;

//Tope de la sirena si nadie la apaga
const unsigned long DURACION_SIRENA_MS = 30000;

// false = sirena continua mientras dure la alarma; true = pulsos de INTERVALO_PARPADEO_MS
const bool SALIDA_INTERMITENTE = false;
const unsigned long INTERVALO_PARPADEO_MS = 300;
const unsigned long INTERVALO_REPORTE_ALARMA_MS = 1000;
// un aviso de alarma silenciosa que no logra salir se sigue intentando este tiempo
const unsigned long VIGENCIA_AVISO_SILENCIOSO_MS = 30000;

bool pirListo = false;

// El AM312 sube su salida ~2 s: se captura con interrupcion
void IRAM_ATTR alDetectarPir(void* arg) {
  pirs[(int)(intptr_t)arg].pulso = true;
}

unsigned long tUltimoEstado = 0;
unsigned long contadorRegistro = 0;
unsigned long enviosExitosos = 0;
unsigned long enviosFallidos = 0;

volatile bool salidaManual = false;

volatile bool sirenaPorAlarma = false;
volatile unsigned long tInicioSirena = 0;

//la alarma se decide aqui y despues se informa al backend
volatile bool alarmaReportadaActiva = false;
volatile bool alarmaConfirmada = false;
char motivoAlarma[20] = "";
char zonaAlarma[20]   = "";
char sensorAlarma[24] = "";
char nodoAlarma[16]   = "";
unsigned long tUltimoReporteAlarma = 0;
volatile unsigned long tDisparoAlarma = 0;

bool wifiEstabaConectado = false;
// el usuario desconecto el Wi-Fi a proposito: no se reconecta hasta "wifi conectar" (o reiniciar)
volatile bool wifiPausado = false;
unsigned long tUltimoIntentoWiFi = 0;

volatile bool emparejando = false;
unsigned long tFinEmparejar = 0;
volatile bool nodoNuevo = false;
volatile bool nodosLlenos = false;
char nombreNuevo[16] = "";
uint8_t macNueva[6];
volatile bool hayDesconocido = false;
uint8_t macDesconocida[6];

BotonLargo botonEmparejar;
#if EMPAREJADO_ECDH
// peticiones de llave: el callback solo las guarda y el ciclo principal las atiende
ParEfimero parHub;
CacheEntrega cacheEntrega;
PaqueteLlave peticionLlave;
uint8_t macPeticionLlave[6];
volatile bool peticionLlavePendiente = false;
#endif

// cola de eventos sin enviar: en flash; si falla, respaldo en RAM
ColaFlash colaFlash;
RegistroCola bufferRam[CAPACIDAD_BUFFER];
int eventosEnBuffer = 0;
uint32_t idArranque = 0;

WiFiClient clienteRed;
WiFiClientSecure clienteTls;
// OBJETO UNICO y permanente: el destructor de HTTPClient cierra la conexion del cliente, asi que
// con un HTTPClient local en cada funcion se cerraba (y se repetia el handshake TLS de ~2.7 s) tras
// cada peticion. Solo lo usa la tarea de red.
HTTPClient httpPersistente;
bool tlsConfigurado = false;

//El esquema de la URL decide HTTP o HTTPS
bool usaHttps() { return cfgServidor.startsWith("https://"); }
bool hayHora() { return time(nullptr) > 1700000000; }

// Con HTTPS tambien exige hora, para validar el certificado
PausaRed pausaRed;
bool redLista() {
  return WiFi.status() == WL_CONNECTED && cfgToken.length() > 0 && (!usaHttps() || hayHora())
         && !pausaRed.enPausa(millis());
}

// Las alarmas ignoran la pausa: ya no bloquean la sirena (van en su propia tarea) y un fallo suelto
// no debe retrasar el aviso 15 s
bool redUrgenteLista() {
  return WiFi.status() == WL_CONNECTED && cfgToken.length() > 0 && (!usaHttps() || hayHora());
}

// sin respuesta del servidor se pausan las peticiones; cualquier respuesta las reanuda
void registrarResultadoRed(int codigo) {
  if (fallaDeRed(codigo)) {
    if (!pausaRed.enPausa(millis())) {
      Serial.print("[Red] Sin respuesta del servidor. Se pausan las peticiones ");
      Serial.print(PAUSA_SIN_INTERNET_MS / 1000);
      Serial.println(" s; los eventos se guardan en la cola.");
    }
    pausaRed.iniciar(millis(), PAUSA_SIN_INTERNET_MS);
  } else {
    pausaRed.limpiar();
  }
}

//NTP: valida el certificado y fecha cada evento
void sincronizarHora() { configTime(0, 0, "pool.ntp.org", "time.google.com"); }

// hora real del evento: la capturada o una reconstruida con millis()
bool horaDeEvento(const RegistroCola& r, uint32_t& ts, const char*& origen) {
  if (r.tsUnix != 0) { ts = r.tsUnix; origen = "dispositivo"; return true; }
  if (r.arranque == idArranque && hayHora()) {
    ts = (uint32_t)time(nullptr) - (millis() - r.ms) / 1000;
    origen = "reconstruido";
    return true;
  }
  return false;
}

//Cliente HTTP o HTTPS segun la URL del servidor
WiFiClient& clienteBackend() {
  if (!usaHttps()) return clienteRed;
  if (!tlsConfigurado) {
    if (HTTPS_VERIFICAR) clienteTls.setCACert(RAIZ_TLS); else clienteTls.setInsecure();
    tlsConfigurado = true;
  }
  return clienteTls;
}

// Diagnostico de conexion: solo imprime cuando la peticion fue lenta o abrio una conexion nueva,
// para saber si el servidor deja abierta la conexion TLS (si no, cada peticion paga el handshake).
const char* CLAVES_DIAG[] = {"Connection"};
bool hayConexionAbierta() { return usaHttps() && clienteTls.connected(); }
void informarConexion(const char* quien, bool teniaConexion, long ms, HTTPClient& http) {
  if (!usaHttps()) return;
  bool abierta = clienteTls.connected();
  if (teniaConexion && abierta && ms <= 800) return;
  Serial.print("[Red] "); Serial.print(quien);
  Serial.print(": conexion_previa="); Serial.print(teniaConexion ? "si" : "no");
  Serial.print(" tiempo="); Serial.print(ms);
  Serial.print(" ms Connection=\""); Serial.print(http.header("Connection"));
  Serial.print("\" sigue_abierta="); Serial.println(abierta ? "si" : "no");
}

bool enviarAlarma(bool activa, bool silenciosa);
void sincronizarAlarma();
void actualizarSalida();
void iniciarEspNow();
void registrarPares();

// Wi-Fi sin bloquear: el ciclo sigue leyendo mientras conecta
void conectarWiFi() {
  if (cfgSsid.length() == 0) return;
  WiFi.begin(cfgSsid.c_str(), cfgClave.length() ? cfgClave.c_str() : nullptr);
  tUltimoIntentoWiFi = millis();
}

void reconectarWiFi() {
  if (cfgSsid.length() == 0) return;
  wifiPausado = false;
  WiFi.setAutoReconnect(true);
  pausaRed.limpiar();
  Serial.print("[WiFi] Conectando a ");
  Serial.println(cfgSsid);
  WiFi.disconnect();
  wifiEstabaConectado = false;
  conectarWiFi();
}

// corta el Wi-Fi y no lo reintenta; ESP-NOW sigue recibiendo y los eventos se guardan en la cola
void desconectarWiFi() {
  wifiPausado = true;
  WiFi.setAutoReconnect(false);
  WiFi.disconnect(false);
  wifiEstabaConectado = false;
  Serial.println("[WiFi] Desconectado a proposito. No se reconecta solo: escribe \"wifi conectar\".");
  Serial.println("       Los sensores siguen funcionando y los eventos quedan en la cola.");
}

//reconecta en segundo plano si se cae la red
void atenderWiFi() {
  if (cfgSsid.length() == 0 || wifiPausado) return;

  if (WiFi.status() == WL_CONNECTED) {
    if (!wifiEstabaConectado) {
      Serial.print("[WiFi] Conectado. IP: ");
      Serial.println(WiFi.localIP());
      wifiEstabaConectado = true;
      sincronizarHora();
    }
    return;
  }

  if (wifiEstabaConectado) {
    Serial.println("[WiFi] Conexion perdida. Los eventos se guardaran localmente.");
    wifiEstabaConectado = false;
    tUltimoIntentoWiFi = millis();
    return;
  }

  if (millis() - tUltimoIntentoWiFi > INTERVALO_RECONEXION_MS) {
    Serial.println("[WiFi] Reintentando conexion en segundo plano.");
    WiFi.disconnect();
    conectarWiFi();
  }
}

void iniciarWiFi() {
  WiFi.mode(WIFI_STA);
  WiFi.setSleep(false);
  iniciarEspNow();
  if (cfgSsid.length() > 0) {
    Serial.print("[WiFi] Conectando a ");
    Serial.println(cfgSsid);
    conectarWiFi();
  }
}

// POST /mediciones; uid_evento evita duplicados si el envio se repite
bool enviarRegistro(const RegistroCola& reg, long &latenciaMs) {
  if (!redLista()) return false;

  HTTPClient& http = httpPersistente;
  http.setTimeout(TIMEOUT_HTTP_MS);
  http.setConnectTimeout(TIMEOUT_CONEXION_MS);
  http.setReuse(usaHttps());
  http.begin(clienteBackend(), cfgServidor + "/mediciones");
  http.addHeader("Content-Type", "application/json");
  http.addHeader("X-Device-Token", cfgToken);

  char uid[24];
  //Uid_evento = arranque + numero: unico por evento
  snprintf(uid, sizeof(uid), "%08lx-%lu", (unsigned long)reg.arranque, (unsigned long)reg.numero);

  JsonDocument doc;
  doc["vivienda_id"]     = cfgVivienda;
  doc["zona"]            = reg.zona;
  doc["nodo_id"]         = reg.nodoId;
  doc["sensor_id"]       = reg.sensorId;
  doc["variable"]        = reg.variable;
  doc["valor"]           = reg.valor;
  doc["unidad"]          = "estado";
  doc["numero_registro"] = reg.numero;
  doc["uid_evento"]      = uid;
  doc["disparo"]         = (reg.banderas & COLA_BANDERA_DISPARO) != 0;
  uint32_t ts; const char* origenTs;
  if (horaDeEvento(reg, ts, origenTs)) { doc["ocurrido_unix"] = ts; doc["origen_tiempo"] = origenTs; }

  String cuerpo;
  serializeJson(doc, cuerpo);

  http.collectHeaders(CLAVES_DIAG, 1);
  bool teniaConexion = hayConexionAbierta();
  unsigned long t0 = millis();
  int codigo = http.POST(cuerpo);
  latenciaMs = (long)(millis() - t0);
  informarConexion("registro", teniaConexion, latenciaMs, http);
  http.end();
  registrarResultadoRed(codigo);

  Serial.print("[POST] registro=");
  Serial.print(reg.numero);
  Serial.print(" ");
  Serial.print(reg.variable);
  Serial.print("=");
  Serial.print(reg.valor);
  Serial.print(" codigo=");
  Serial.print(codigo);
  Serial.print(" latencia=");
  Serial.print(latenciaMs);
  Serial.println(" ms");

  if (codigo == 401 || codigo == 403) Serial.println("   Token rechazado. Revisa el comando token.");
  // 200 = el servidor ya lo tenia: tambien cuenta como entregado
  return (codigo == 201 || codigo == 200);
}

//guarda en flash (sobrevive a reinicios) o, si falla, en RAM
void guardarEnBuffer(const RegistroCola& reg) {
  if (colaFlash.disponible()) {
    if (colaFlash.agregar(reg)) {
      Serial.print("[Cola] Guardado en flash. Pendientes: ");
      Serial.println(colaFlash.pendientes());
      return;
    }
    Serial.println("[Cola] No se pudo escribir en flash. Se usa la RAM.");
  }
  if (eventosEnBuffer >= CAPACIDAD_BUFFER) {
    Serial.println("[Buffer] RAM llena. Se descarta el evento mas antiguo.");
    for (int i = 1; i < CAPACIDAD_BUFFER; i++) bufferRam[i - 1] = bufferRam[i];
    eventosEnBuffer = CAPACIDAD_BUFFER - 1;
  }
  bufferRam[eventosEnBuffer++] = reg;
  Serial.print("[Buffer] Eventos pendientes en RAM: ");
  Serial.println(eventosEnBuffer);
}

uint32_t eventosPendientes() {
  return colaFlash.pendientes() + (uint32_t)eventosEnBuffer;
}

// envia lo pendiente en orden y se detiene en el primer fallo
void intentarVaciarBuffer() {
  if (eventosPendientes() == 0 || !redLista()) return;

  int enviados = 0;
  RegistroCola r;
  while (enviados < MAX_ENVIOS_POR_PASADA && colaFlash.pendientes() > 0 && colaFlash.siguiente(r)) {
    long lat = 0;
    if (!enviarRegistro(r, lat)) return;
    //Solo se borra de flash cuando el servidor confirmo
    colaFlash.confirmar();
    enviosExitosos++;
    enviados++;
  }

  if (eventosEnBuffer > 0 && enviados < MAX_ENVIOS_POR_PASADA) {
    int ok = 0;
    for (int i = 0; i < eventosEnBuffer && enviados < MAX_ENVIOS_POR_PASADA; i++) {
      long lat = 0;
      if (!enviarRegistro(bufferRam[i], lat)) break;
      ok++; enviados++; enviosExitosos++;
    }
    if (ok > 0) {
      for (int i = ok; i < eventosEnBuffer; i++) bufferRam[i - ok] = bufferRam[i];
      eventosEnBuffer -= ok;
    }
  }

  if (enviados > 0) {
    Serial.print("[Cola] Sincronizados: ");
    Serial.print(enviados);
    Serial.print(". Restantes: ");
    Serial.println(eventosPendientes());
  }
}

void guardarDatosAlarma(const char* variable, const char* zona, const char* sensorId, const char* nodoId) {
  strncpy(motivoAlarma, variable, sizeof(motivoAlarma) - 1); motivoAlarma[sizeof(motivoAlarma) - 1] = '\0';
  strncpy(zonaAlarma, zona, sizeof(zonaAlarma) - 1);         zonaAlarma[sizeof(zonaAlarma) - 1] = '\0';
  strncpy(sensorAlarma, sensorId, sizeof(sensorAlarma) - 1); sensorAlarma[sizeof(sensorAlarma) - 1] = '\0';
  strncpy(nodoAlarma, nodoId, sizeof(nodoAlarma) - 1);       nodoAlarma[sizeof(nodoAlarma) - 1] = '\0';
}

// ---- Puente entre el ciclo principal y la tarea de red ----
// El ciclo principal nunca espera a la red: deja el registro en esta cola y la tarea de red lo envia.
struct EntradaSalida {
  RegistroCola reg;
  unsigned long tEntrada;   // cuando llego el paquete (ms)
};
const int CAP_SALIDA_RED = 16;
EntradaSalida colaSalidaRed[CAP_SALIDA_RED];
volatile int salRedEscribir = 0;
volatile int salRedLeer = 0;
unsigned long descartadosSalidaRed = 0;

unsigned long tEntradaEvento = 0;        // cuando llego (ESP-NOW) el paquete que se esta procesando
volatile bool alarmaUrgente = false;     // hay una alarma nueva: se avisa sin esperar el intervalo
volatile bool silenciosaPendiente = false;
unsigned long tSilenciosa = 0;
unsigned long tUltimoIntentoSilenciosa = 0;

bool encolarParaRed(const RegistroCola& reg, unsigned long tEntrada) {
  // la tarea de red vacia esta cola al instante; la espera solo ocurre si va muy atrasada
  for (int i = 0; i < 200; i++) {
    int sig = (salRedEscribir + 1) % CAP_SALIDA_RED;
    if (sig != salRedLeer) {
      colaSalidaRed[salRedEscribir].reg = reg;
      colaSalidaRed[salRedEscribir].tEntrada = tEntrada;
      __sync_synchronize();
      salRedEscribir = sig;
      return true;
    }
    delay(10);
  }
  descartadosSalidaRed++;
  return false;
}

// Suena solo si esta armado, es alarma y no hay modo silencioso; siempre se registra
void procesarEvento(const char* variable, const char* zona,
                    const char* sensorId, const char* nodoId, int valor, bool esAlarma) {
  contadorRegistro++;

  Serial.print("[Evento] registro=");
  Serial.print(contadorRegistro);
  Serial.print(" ");
  Serial.print(variable);
  Serial.print(" valor=");
  Serial.print(valor);
  Serial.print(" zona=");
  Serial.print(zona);
  Serial.print(" sensor=");
  Serial.print(sensorId);
  Serial.print(" nodo=");
  Serial.println(nodoId);

  //alarma: se avisa antes de registrar la medicion para no retrasar la notificacion
  if (esAlarma && sistemaArmado) {
    guardarDatosAlarma(variable, zona, sensorId, nodoId);
    if (modoSilencioso) {
      Serial.println("   ALARMA en modo silencioso. Se notifica sin activar la salida.");
      tDisparoAlarma = tEntradaEvento ? tEntradaEvento : millis();
      tUltimoIntentoSilenciosa = millis() - INTERVALO_REPORTE_ALARMA_MS;
      tSilenciosa = millis();
      silenciosaPendiente = true;   // la tarea de red lo envia de inmediato
    } else {
      Serial.println("   ALARMA. Se activa la salida audible.");
      if (!sirenaPorAlarma) {
        alarmaConfirmada = false;
        alarmaReportadaActiva = false;
      }
      tInicioSirena = millis();
      tDisparoAlarma = tEntradaEvento ? tEntradaEvento : tInicioSirena;
      alarmaUrgente = true;
      // la tarea de la sirena la enciende en menos de 10 ms y la de red avisa al backend
      sirenaPorAlarma = true;
    }
  } else if (esAlarma) {
    Serial.println("   Sistema desarmado. Solo se registra el evento.");
  }

  // el evento lleva la hora a la que OCURRIO, no a la que llegue al servidor
  RegistroCola reg;
  memset(&reg, 0, sizeof(reg));
  reg.arranque = idArranque;
  reg.numero   = contadorRegistro;
  reg.ms       = millis();
  reg.tsUnix   = hayHora() ? (uint32_t)time(nullptr) : 0;
  reg.valor    = (int16_t)valor;
  reg.banderas = (esAlarma && sistemaArmado) ? COLA_BANDERA_DISPARO : 0;
  strncpy(reg.variable, variable, sizeof(reg.variable) - 1);
  strncpy(reg.zona, zona, sizeof(reg.zona) - 1);
  strncpy(reg.sensorId, sensorId, sizeof(reg.sensorId) - 1);
  strncpy(reg.nodoId, nodoId, sizeof(reg.nodoId) - 1);

  // la red va en otra tarea: aqui solo se deja el registro en la cola de salida
  if (!encolarParaRed(reg, tEntradaEvento ? tEntradaEvento : millis())) {
    Serial.println("   AVISO: la cola hacia la red esta llena. No se pudo encolar este evento.");
  }
  if (tEntradaEvento) {
    Serial.print("[Tiempo] Evento procesado ");
    Serial.print((long)(millis() - tEntradaEvento));
    Serial.println(" ms despues de llegar el paquete.");
  }
}

// POST /alarma; silenciosa = solo notificar (no hay sirena que apagar)
bool enviarAlarma(bool activa, bool silenciosa) {
  if (!redUrgenteLista()) return false;

  HTTPClient& http = httpPersistente;
  http.setTimeout(TIMEOUT_HTTP_MS);
  http.setConnectTimeout(TIMEOUT_CONEXION_MS);
  http.setReuse(usaHttps());
  http.begin(clienteBackend(), cfgServidor + "/alarma");
  http.addHeader("Content-Type", "application/json");
  http.addHeader("X-Device-Token", cfgToken);

  JsonDocument doc;
  doc["vivienda_id"] = cfgVivienda;
  doc["nodo_id"]     = nodoAlarma[0] ? nodoAlarma : NODO_ID;
  doc["activa"]      = activa;
  if (activa) {
    doc["motivo"]    = motivoAlarma;
    doc["zona"]      = zonaAlarma;
    doc["sensor_id"] = sensorAlarma;
    doc["silenciosa"] = silenciosa;
    if (tDisparoAlarma) doc["retraso_ms"] = (unsigned long)(millis() - tDisparoAlarma);
  }
  String cuerpo;
  serializeJson(doc, cuerpo);

  http.collectHeaders(CLAVES_DIAG, 1);
  bool teniaConexion = hayConexionAbierta();
  unsigned long t0 = millis();
  int codigo = http.POST(cuerpo);
  long latenciaMs = (long)(millis() - t0);
  informarConexion("alarma", teniaConexion, latenciaMs, http);
  http.end();
  registrarResultadoRed(codigo);

  Serial.print("[Alarma] Aviso al backend activa=");
  Serial.print(activa ? "true" : "false");
  Serial.print(silenciosa ? " (silenciosa)" : "");
  Serial.print(" codigo=");
  Serial.print(codigo);
  Serial.print(" latencia=");
  Serial.print(latenciaMs);
  Serial.print(" ms");
  if (activa && tDisparoAlarma) {
    Serial.print(" desde_el_evento=");
    Serial.print((long)(millis() - tDisparoAlarma));
    Serial.print(" ms");
  }
  Serial.println();

  return (codigo == 200);
}

//mantiene al backend al tanto de si la alarma suena; sin red queda pendiente
void sincronizarAlarma() {
  bool deseada = sirenaPorAlarma;
  if (alarmaReportadaActiva == deseada) return;
  if (!redUrgenteLista()) return;
  // una alarma nueva sale sin esperar; los reintentos si respetan el intervalo
  if (!alarmaUrgente && millis() - tUltimoReporteAlarma < INTERVALO_REPORTE_ALARMA_MS) return;

  alarmaUrgente = false;
  tUltimoReporteAlarma = millis();
  // se guarda lo que se informo: la sirena puede cambiar mientras la peticion esta en curso
  if (enviarAlarma(deseada, false)) {
    alarmaReportadaActiva = deseada;
    // el backend ya acepto la alarma: si luego la ve apagada, la apagaron desde la app.
    // Antes solo se "confirmaba" al verla activa en un sondeo, y con peticiones lentas ese sondeo
    // podia no ocurrir nunca: apagar desde la app no detenia la sirena.
    if (deseada) alarmaConfirmada = true;
  }
}

// Lo mas urgente de la red: el aviso de alarma va siempre antes que registros, estado o latidos
void atenderAlarmaUrgente() {
  if (silenciosaPendiente) {
    if (millis() - tSilenciosa > VIGENCIA_AVISO_SILENCIOSO_MS) {
      silenciosaPendiente = false;
      Serial.println("[Alarma] Aviso silencioso descartado: no se pudo enviar a tiempo.");
    } else if (redUrgenteLista() && millis() - tUltimoIntentoSilenciosa >= INTERVALO_REPORTE_ALARMA_MS) {
      tUltimoIntentoSilenciosa = millis();
      if (enviarAlarma(true, true)) silenciosaPendiente = false;
    }
  }
  sincronizarAlarma();
}

// Envia un registro con reintentos; si no sale (o hay cola pendiente) lo guarda para despues
void despacharRegistro(const RegistroCola& reg, unsigned long tEntrada) {
  bool enviado = false;
  long latencia = 0;

  if (!redLista()) {
    Serial.println("   Sin conexion. El evento se conserva en la cola.");
  // Si ya hay eventos esperando, este va detras para respetar el orden
  } else if (eventosPendientes() > 0) {
    Serial.println("   Hay eventos pendientes: se encola para respetar el orden.");
  } else {
    for (int intento = 1; intento <= MAX_REINTENTOS && !enviado && redLista(); intento++) {
      if (intento > 1) { Serial.print("   [Reintento "); Serial.print(intento); Serial.println("]"); delay(500); }
      atenderAlarmaUrgente();
      enviado = enviarRegistro(reg, latencia);
    }
  }

  if (enviado) {
    enviosExitosos++;
    Serial.print("[Tiempo] Del paquete al servidor: ");
    Serial.print((long)(millis() - tEntrada));
    Serial.print(" ms (el envio tomo ");
    Serial.print(latencia);
    Serial.print(" ms). Heap libre: ");
    Serial.println(ESP.getFreeHeap());
  } else {
    enviosFallidos++;
    guardarEnBuffer(reg);
  }

  Serial.print("[Contadores] exitosos=");
  Serial.print(enviosExitosos);
  Serial.print(" fallidos=");
  Serial.println(enviosFallidos);
}

void apagarAlarmaLocal(const char* motivo) {
  if (!sirenaPorAlarma) return;
  sirenaPorAlarma = false;
  alarmaConfirmada = false;
  Serial.print("[Alarma] Apagada. Motivo: ");
  Serial.println(motivo);
}

// escribe en flash solo cuando el valor cambia
void guardarEstadoArmado() {
  if (sistemaArmado != armadoGuardado || !prefs.isKey("armado")) {
    prefs.putBool("armado", sistemaArmado);
    armadoGuardado = sistemaArmado;
  }
  if (modoSilencioso != silencioGuardado || !prefs.isKey("silencio")) {
    prefs.putBool("silencio", modoSilencioso);
    silencioGuardado = modoSilencioso;
  }
}

//Pregunta al backend si la casa esta armada, hay modo silencioso o alarma remota
void consultarEstado() {
  if (!redLista()) return;

  HTTPClient& http = httpPersistente;
  http.setTimeout(TIMEOUT_HTTP_MS);
  http.setConnectTimeout(TIMEOUT_CONEXION_MS);
  http.setReuse(usaHttps());
  http.begin(clienteBackend(), cfgServidor + "/estado?vivienda_id=" + cfgVivienda);
  http.addHeader("X-Device-Token", cfgToken);
  http.collectHeaders(CLAVES_DIAG, 1);
  bool teniaConexion = hayConexionAbierta();
  unsigned long tGet = millis();
  int codigo = http.GET();
  informarConexion("estado", teniaConexion, (long)(millis() - tGet), http);
  registrarResultadoRed(codigo);

  if (codigo == 200) {
    JsonDocument doc;
    if (!deserializeJson(doc, http.getString())) {
      bool armadoAntes = sistemaArmado;
      sistemaArmado  = doc["armado"]          | false;
      armadoConocido = true;
      modoSilencioso = doc["modo_silencioso"] | false;
      salidaManual   = doc["actuador_activo"] | false;
      bool alarmaRemota = doc["alarma_activa"] | false;

      if (armadoAntes != sistemaArmado) {
        Serial.print("[Estado] El sistema quedo ");
        Serial.println(sistemaArmado ? "ARMADO" : "DESARMADO");
      }
      guardarEstadoArmado();

      static int alarmaRemotaVista = -1;
      int alarmaRemotaAhora = alarmaRemota ? 1 : 0;
      if (sirenaPorAlarma && alarmaRemotaAhora != alarmaRemotaVista) {
        Serial.print("[Estado] Sirena sonando; el backend reporta alarma_activa=");
        Serial.print(alarmaRemota ? "true" : "false");
        Serial.print(" (confirmada=");
        Serial.print(alarmaConfirmada ? "si" : "no");
        Serial.println(")");
      }
      alarmaRemotaVista = alarmaRemotaAhora;

      if (sirenaPorAlarma) {
        if (!sistemaArmado) {
          apagarAlarmaLocal("el sistema se desarmo");
        } else if (alarmaRemota) {
          alarmaConfirmada = true;
        // El backend la tenia activa y ya no: la apagaron desde la app
        } else if (alarmaConfirmada) {

          apagarAlarmaLocal("apagada desde la aplicacion");
        }
      }
    }
  } else if (codigo == 401 || codigo == 403) {
    Serial.println("[Estado] Token rechazado. Revisa el comando token.");
  }
  http.end();
}

//sirena y LED: por alarma en curso o prueba manual (parpadea si SALIDA_INTERMITENTE)
void actualizarSalida() {
  if (sirenaPorAlarma && millis() - tInicioSirena > DURACION_SIRENA_MS) {
    apagarAlarmaLocal("se cumplio el tiempo maximo de sirena");
  }

  bool activa = sirenaPorAlarma || salidaManual;
  bool nivel = false;
  if (activa) {
    nivel = SALIDA_INTERMITENTE ? ((millis() / INTERVALO_PARPADEO_MS) % 2 == 0) : true;
  }
  digitalWrite(PIN_SALIDA, nivel ? HIGH : LOW);
  // el LED sigue a la sirena; si no suena y la ventana de emparejar esta abierta, parpadea rapido
  bool led = nivel;
  if (!activa && emparejando) led = (millis() / 150) % 2 == 0;
  digitalWrite(PIN_LED_ESTADO, led ? HIGH : LOW);
}

// recepcion ESP-NOW: el callback solo copia el paquete y el ciclo principal lo procesa
const int CAP_COLA_RX = 32;
PaqueteSensor colaRx[CAP_COLA_RX];
uint8_t colaRxMac[CAP_COLA_RX][6];
int8_t colaRxRssi[CAP_COLA_RX];
unsigned long colaRxMs[CAP_COLA_RX];
volatile int rxEscribir = 0;
volatile int rxLeer = 0;

//Acepta al C3 que pide enlazarse y contesta por broadcast con la MAC de ese C3
void responderEmparejamiento(const uint8_t* mac, const PaqueteSensor* peticion) {
  if (!emparejando) return;
  if (indicePareado(mac) < 0) {
    if (numPareados >= MAX_PAREADOS) { nodosLlenos = true; return; }
    memcpy(pareados[numPareados++], mac, 6);
  }

  memcpy(macNueva, mac, 6);
  strncpy(nombreNuevo, peticion->nodoId, sizeof(nombreNuevo) - 1);
  nombreNuevo[sizeof(nombreNuevo) - 1] = '\0';
  nodoNuevo = true;

  PaqueteSensor r;
  memset(&r, 0, sizeof(r));
  r.magia[0] = 'S';
  r.magia[1] = 'R';
  r.version = 1;
  r.tipo = TIPO_RESPUESTA;
  r.secuencia = peticion->secuencia;
  strncpy(r.nodoId, NODO_ID, sizeof(r.nodoId) - 1);
  snprintf(r.variable, sizeof(r.variable), "%02X%02X%02X%02X%02X%02X",
           mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
  firmarPaquete(&r);
  esp_now_send(MAC_BROADCAST, (const uint8_t*)&r, sizeof(r));
}

// Contesta de inmediato si la casa esta armada (el C3 solo escucha un instante)
void responderArmado(const uint8_t* mac, uint32_t secuencia) {
  if (!armadoConocido) return;
  PaqueteSensor r;
  memset(&r, 0, sizeof(r));
  r.magia[0] = 'S';
  r.magia[1] = 'R';
  r.version = 1;
  r.tipo = TIPO_ARMADO;
  r.secuencia = secuencia;
  strncpy(r.nodoId, NODO_ID, sizeof(r.nodoId) - 1);
  snprintf(r.variable, sizeof(r.variable), "%02X%02X%02X%02X%02X%02X",
           mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
  r.valor = sistemaArmado ? 1 : 0;
  firmarPaquete(&r);
  if (cifradoActivo) {
    if (!esp_now_is_peer_exist(mac)) return;
    esp_now_send(mac, (const uint8_t*)&r, sizeof(r));
  } else {
    esp_now_send(MAC_BROADCAST, (const uint8_t*)&r, sizeof(r));
  }
}

//callback: valida firma, filtra nodos no emparejados y encola el paquete
void guardarPaqueteRx(const uint8_t* mac, const uint8_t* datos, int largo, int rssi) {
#if EMPAREJADO_ECDH
  // peticion de llave de un C3 nuevo: solo se guarda; se atiende en el ciclo principal
  if (largo == (int)sizeof(PaqueteLlave)) {
    if (emparejando && ENTREGAR_LLAVE_AUTOMATICA && !peticionLlavePendiente) {
      memcpy(&peticionLlave, datos, sizeof(PaqueteLlave));
      memcpy(macPeticionLlave, mac, 6);
      peticionLlavePendiente = true;
    }
    return;
  }
#endif
  if (largo != (int)sizeof(PaqueteSensor)) return;
  const PaqueteSensor* p = (const PaqueteSensor*)datos;
  if (p->magia[0] != 'S' || p->magia[1] != 'R' || p->version != 1) return;
  if (!paqueteAutentico(p)) return;

  if (p->tipo == TIPO_EMPAREJAR) { responderEmparejamiento(mac, p); return; }
  if (p->tipo == TIPO_RESPUESTA || p->tipo == TIPO_ARMADO) return;
  if (!macPermitida(mac)) {
    memcpy(macDesconocida, mac, 6);
    hayDesconocido = true;
    return;
  }
  if (p->tipo == TIPO_EVENTO || p->tipo == TIPO_ESTADO || p->tipo == TIPO_HOLA) responderArmado(mac, p->secuencia);

  int sig = (rxEscribir + 1) % CAP_COLA_RX;
  if (sig == rxLeer) return;
  memcpy(&colaRx[rxEscribir], datos, sizeof(PaqueteSensor));
  memcpy(colaRxMac[rxEscribir], mac, 6);
  colaRxRssi[rxEscribir] = (int8_t)rssi;
  colaRxMs[rxEscribir] = millis();
  rxEscribir = sig;
}

// la firma de este callback cambia desde IDF 5
#if ESP_IDF_VERSION >= ESP_IDF_VERSION_VAL(5, 0, 0)
void alRecibirEspNow(const esp_now_recv_info_t* info, const uint8_t* datos, int largo) {
  guardarPaqueteRx(info->src_addr, datos, largo, info->rx_ctrl ? info->rx_ctrl->rssi : 0);
}
#else
void alRecibirEspNow(const uint8_t* mac, const uint8_t* datos, int largo) {
  guardarPaqueteRx(mac, datos, largo, 0);
}
#endif

//Anti-replay: se descarta la secuencia repetida o menor a la ultima aceptada
const int MAX_ORIGENES = 8;
OrigenRemoto origenes[MAX_ORIGENES];

bool esDuplicado(const uint8_t* mac, uint32_t secuencia) {
  for (int i = 0; i < MAX_ORIGENES; i++) {
    if (origenes[i].usado && memcmp(origenes[i].mac, mac, 6) == 0) {
      if (secuencia <= origenes[i].ultimaSecuencia) return true;
      origenes[i].ultimaSecuencia = secuencia;
      return false;
    }
  }
  for (int i = 0; i < MAX_ORIGENES; i++) {
    if (!origenes[i].usado) {
      origenes[i].usado = true;
      memcpy(origenes[i].mac, mac, 6);
      origenes[i].ultimaSecuencia = secuencia;
      return false;
    }
  }
  return true;
}

// Ultimo estado de cada sensor remoto
EstadoRemoto estadosRemotos[8];

EstadoRemoto* buscarEstado(const char* sensorId) {
  for (int i = 0; i < 8; i++) {
    if (estadosRemotos[i].usado && strcmp(estadosRemotos[i].sensorId, sensorId) == 0) return &estadosRemotos[i];
  }
  return nullptr;
}

EstadoRemoto* crearEstado(const char* sensorId, int valor) {
  for (int i = 0; i < 8; i++) {
    if (!estadosRemotos[i].usado) {
      estadosRemotos[i].usado = true;
      strncpy(estadosRemotos[i].sensorId, sensorId, sizeof(estadosRemotos[i].sensorId) - 1);
      estadosRemotos[i].sensorId[sizeof(estadosRemotos[i].sensorId) - 1] = '\0';
      estadosRemotos[i].valor = valor;
      return &estadosRemotos[i];
    }
  }
  return nullptr;
}

//latido: reporta nodos y sensores (cada 30 s o al ver algo nuevo)
const unsigned long LATIDO_INTERVALO_MS = 30000;

NodoVisto nodosVistos[MAX_NODOS];
bool latidoUrgente = false;
unsigned long tUltimoLatido = 0;

// marca que el nodo sigue vivo
NodoVisto* tocarNodoVisto(const char* nodoId, int rssi) {
  NodoVisto* libre = nullptr;
  for (int i = 0; i < MAX_NODOS; i++) {
    if (nodosVistos[i].usado && strcmp(nodosVistos[i].nodoId, nodoId) == 0) {
      nodosVistos[i].ultimoMs = millis();
      if (rssi != 0) nodosVistos[i].rssi = rssi;
      return &nodosVistos[i];
    }
    if (!nodosVistos[i].usado && !libre) libre = &nodosVistos[i];
  }
  if (!libre) return nullptr;
  memset(libre, 0, sizeof(*libre));
  libre->usado = true;
  strncpy(libre->nodoId, nodoId, sizeof(libre->nodoId) - 1);
  libre->ultimoMs = millis();
  libre->rssi = rssi;
  latidoUrgente = true;
  return libre;
}

//Memoriza cada sensor nuevo para que la app lo descubra sola
void recordarSensor(NodoVisto* n, const char* sensorId, const char* variable, const char* zona) {
  if (!n || !sensorId[0]) return;
  for (int i = 0; i < n->numSensores; i++) {
    if (strcmp(n->sensores[i].sensorId, sensorId) == 0) return;
  }
  if (n->numSensores >= MAX_SENSORES_NODO) return;
  SensorVisto &s = n->sensores[n->numSensores++];
  strncpy(s.sensorId, sensorId, sizeof(s.sensorId) - 1);
  strncpy(s.variable, variable, sizeof(s.variable) - 1);
  strncpy(s.zona, zona, sizeof(s.zona) - 1);
  latidoUrgente = true;
}

// POST /nodos/latido con los nodos, sus sensores y hace cuanto hablo cada uno
void enviarLatidos() {
  if (!redLista()) return;
  tUltimoLatido = millis();
  latidoUrgente = false;

  JsonDocument doc;
  JsonArray lista = doc["nodos"].to<JsonArray>();

  if (NUM_CONTACTOS + NUM_PIRS > 0) {
    JsonObject o = lista.add<JsonObject>();
    o["nodo_id"] = NODO_ID;
    o["hace_s"] = 0;
    JsonArray ss = o["sensores"].to<JsonArray>();
    for (int i = 0; i < NUM_CONTACTOS; i++) {
      JsonObject s = ss.add<JsonObject>();
      s["sensor_id"] = contactos[i].sensorId; s["variable"] = "estado_puerta"; s["zona"] = contactos[i].zona;
    }
    for (int i = 0; i < NUM_PIRS; i++) {
      JsonObject s = ss.add<JsonObject>();
      s["sensor_id"] = pirs[i].sensorId; s["variable"] = "movimiento"; s["zona"] = pirs[i].zona;
    }
  }

  for (int i = 0; i < MAX_NODOS; i++) {
    NodoVisto &n = nodosVistos[i];
    if (!n.usado) continue;
    JsonObject o = lista.add<JsonObject>();
    o["nodo_id"] = n.nodoId;
    o["hace_s"] = (millis() - n.ultimoMs) / 1000;
    if (n.rssi != 0) o["rssi"] = n.rssi;
    JsonArray ss = o["sensores"].to<JsonArray>();
    for (int j = 0; j < n.numSensores; j++) {
      JsonObject s = ss.add<JsonObject>();
      s["sensor_id"] = n.sensores[j].sensorId;
      s["variable"] = n.sensores[j].variable;
      s["zona"] = n.sensores[j].zona;
    }
  }

  String cuerpo;
  serializeJson(doc, cuerpo);

  HTTPClient& http = httpPersistente;
  http.setTimeout(TIMEOUT_HTTP_MS);
  http.setConnectTimeout(TIMEOUT_CONEXION_MS);
  http.setReuse(usaHttps());
  http.begin(clienteBackend(), cfgServidor + "/nodos/latido");
  http.addHeader("Content-Type", "application/json");
  http.addHeader("X-Device-Token", cfgToken);
  int codigo = http.POST(cuerpo);
  http.end();
  registrarResultadoRed(codigo);

  Serial.print("[Latido] nodos="); Serial.print(lista.size());
  Serial.print(" codigo="); Serial.println(codigo);
  if (codigo == 401 || codigo == 403) Serial.println("   Token rechazado. Revisa el comando token.");
  if (codigo != 200) latidoUrgente = false;
}

void atenderLatidos() {
  unsigned long espera = latidoUrgente ? 1500 : LATIDO_INTERVALO_MS;
  if (millis() - tUltimoLatido >= espera) enviarLatidos();
}

//un paquete de un C3: evento (puede disparar alarma) o estado periodico
void procesarPaqueteRemoto(PaqueteSensor &p, const uint8_t* mac, int rssi) {
  p.nodoId[sizeof(p.nodoId) - 1] = '\0';
  p.sensorId[sizeof(p.sensorId) - 1] = '\0';
  p.variable[sizeof(p.variable) - 1] = '\0';
  p.zona[sizeof(p.zona) - 1] = '\0';

  NodoVisto* nodo = tocarNodoVisto(p.nodoId, rssi);
  if (p.tipo == TIPO_HOLA) return;

  bool esContacto = strcmp(p.variable, "estado_puerta") == 0;
  bool esMovimiento = strcmp(p.variable, "movimiento") == 0;
  if (!esContacto && !esMovimiento) return;
  recordarSensor(nodo, p.sensorId, p.variable, p.zona);
  if (esDuplicado(mac, p.secuencia)) return;

  Serial.print("[ESP-NOW] ");
  Serial.print(p.tipo == TIPO_EVENTO ? "evento" : "estado");
  Serial.print(" de ");
  Serial.print(p.nodoId);
  Serial.print(": ");
  Serial.print(p.sensorId);
  Serial.print(" valor=");
  Serial.println(p.valor);

  if (p.tipo == TIPO_EVENTO) {
    if (esContacto) {
      EstadoRemoto* e = buscarEstado(p.sensorId);
      if (e) e->valor = p.valor; else crearEstado(p.sensorId, p.valor);
    }
    procesarEvento(p.variable, p.zona, p.sensorId, p.nodoId, p.valor, p.valor == 1);
    return;
  }

  // el primer estado se registra sin alarma; si el contacto cambio, se corrige el evento perdido
  if (p.tipo == TIPO_ESTADO) {
    EstadoRemoto* e = buscarEstado(p.sensorId);
    if (!e) {

      crearEstado(p.sensorId, p.valor);
      procesarEvento(p.variable, p.zona, p.sensorId, p.nodoId, p.valor, false);
    } else if (esContacto && e->valor != p.valor) {

      e->valor = p.valor;
      procesarEvento(p.variable, p.zona, p.sensorId, p.nodoId, p.valor, p.valor == 1);
    }
  }
}

//Saca los paquetes de la cola de recepcion
void atenderRemotos() {
  while (rxLeer != rxEscribir) {
    PaqueteSensor p;
    uint8_t mac[6];
    int8_t rssi = colaRxRssi[rxLeer];
    unsigned long tLlegada = colaRxMs[rxLeer];
    memcpy(&p, &colaRx[rxLeer], sizeof(p));
    memcpy(mac, colaRxMac[rxLeer], 6);
    rxLeer = (rxLeer + 1) % CAP_COLA_RX;
    tEntradaEvento = tLlegada;
    procesarPaqueteRemoto(p, mac, rssi);
    tEntradaEvento = 0;
  }
}

// Abre la ventana para enlazar C3: 2 min por comando o boton, 10 min si no hay nodos al encender
void abrirEmparejamiento(unsigned long duracionMs) {
#if EMPAREJADO_ECDH
  // cada ventana usa claves temporales nuevas
  parHub.listo = false;
  cacheEntrega.invalidar();
  peticionLlavePendiente = false;
#endif
  emparejando = true;
  tFinEmparejar = millis() + duracionMs;
  Serial.print("[Emparejar] Abierto por ");
  Serial.print(duracionMs / 60000);
  Serial.println(" min. Enciende el C3: se enlaza solo (el LED parpadea mientras esta abierto).");
}

#if EMPAREJADO_ECDH
// Atiende la peticion de llave que dejo el callback: calcula y responde por broadcast
void atenderEntregaLlave() {
  if (!peticionLlavePendiente) return;
  PaqueteLlave req, resp;
  uint8_t mac[6];
  memcpy(&req, &peticionLlave, sizeof(req));
  memcpy(mac, macPeticionLlave, 6);
  peticionLlavePendiente = false;

  EmpResultado r = empResponder(emparejando && ENTREGAR_LLAVE_AUTOMATICA, cifradoActivo,
                                parHub, cacheEntrega, mac, req, llaveMaestra, resp);
  if (r == EMP_IGNORAR) return;
  esp_now_send(MAC_BROADCAST, (const uint8_t*)&resp, sizeof(resp));
  if (r == EMP_NUEVA) {
    Serial.print("[Emparejar] Llave entregada al C3 ");
    Serial.println(macATexto(mac));
  }
}
#else
void atenderEntregaLlave() {}
#endif

// BOOT mantenido 3 s: abre la ventana de emparejar sin usar la computadora
void atenderBotonEmparejar() {
  if (botonEmparejar.actualizar(digitalRead(PIN_BOTON_EMPAREJAR) == LOW, millis(), BOTON_LARGO_MS)) {
    Serial.println("[Emparejar] Boton BOOT mantenido 3 s.");
    abrirEmparejamiento(DURACION_EMPAREJAR_MS);
  }
}

//guarda y avisa lo ocurrido en la recepcion (corre en el ciclo principal)
void atenderEmparejamiento() {
  if (nodoNuevo) {
    nodoNuevo = false;
    registrarPares();
    guardarNodos();
    Serial.print("[Emparejar] Nodo enlazado: ");
    Serial.print(nombreNuevo);
    Serial.print(" (");
    Serial.print(macATexto(macNueva));
    Serial.println(")");
  }
  if (nodosLlenos) {
    nodosLlenos = false;
    Serial.println("[Emparejar] Ya hay 6 nodos. Usa olvidarnodos para liberar espacio.");
  }
  if (emparejando && (long)(millis() - tFinEmparejar) >= 0) {
    emparejando = false;
    Serial.println("[Emparejar] Cerrado.");
  }

  static unsigned long tAviso = 0;
  if (hayDesconocido) {
    hayDesconocido = false;
    if (millis() - tAviso > 10000) {
      tAviso = millis();
      Serial.print("[ESP-NOW] Paquete de un nodo sin emparejar (");
      Serial.print(macATexto(macDesconocida));
      Serial.println("). Escribe emparejar para aceptarlo.");
    }
  }
}

String lineaSerie;

String enmascarar(const String& s, int visibles) {
  if (s.length() == 0) return "(vacio)";
  if ((int)s.length() <= visibles) return "****";
  return s.substring(0, visibles) + "...";
}

void imprimirMac(const char* etiqueta) {
  uint8_t mac[6];
  esp_read_mac(mac, ESP_MAC_WIFI_STA);
  Serial.print(etiqueta);
  Serial.println(macATexto(mac));
}

void mostrarConfig() {
  Serial.println("---------- Configuracion ----------");
  Serial.print("Red:        "); Serial.println(cfgSsid.length() ? cfgSsid : String("(sin configurar)"));
  Serial.print("Clave:      "); Serial.println(cfgClave.length() ? "****" : "(vacia)");
  Serial.print("Wi-Fi:      "); Serial.println(WiFi.status() == WL_CONNECTED ? "conectado" : "sin conexion");
  Serial.print("Servidor:   "); Serial.println(cfgServidor);
  Serial.print("Token:      "); Serial.println(enmascarar(cfgToken, 6));
  Serial.print("Vivienda:   "); Serial.println(cfgVivienda);
  Serial.print("Nodos C3:   "); Serial.println(numPareados);
  Serial.print("Emparejar:  "); Serial.println(emparejando ? "ventana ABIERTA" : "cerrada (manten BOOT 3 s o escribe emparejar)");
  Serial.print("Cifrado:    "); Serial.println(cifradoActivo ? "activo (llave guardada)" : "INACTIVO (sin llave)");
  Serial.print("Armado:     "); Serial.println(armadoConocido ? (sistemaArmado ? "ARMADO (ultimo estado conocido)" : "desarmado (ultimo estado conocido)") : "sin dato (se asume desarmado)");
  Serial.print("Hora:       "); Serial.println(hayHora() ? "sincronizada (NTP)" : "sin hora (los eventos se fechan al recuperar la red)");
  Serial.print("Cola:       "); Serial.print(eventosPendientes()); Serial.print(" pendientes");
  Serial.println(colaFlash.disponible() ? " (en flash)" : " (SOLO RAM: no se pudo montar la flash)");
  if (colaFlash.perdidos() > 0) { Serial.print("            descartados por cola llena: "); Serial.println(colaFlash.perdidos()); }
  Serial.println("-----------------------------------");
}

void mostrarAyuda() {
  Serial.println("Comandos:");
  Serial.println("  wifi NOMBRE      nombre de la red Wi-Fi");
  Serial.println("  clave PASSWORD   clave de la red (sin valor = red abierta)");
  Serial.println("  conectar         reintenta la conexion con lo guardado (igual: wifi conectar)");
  Serial.println("  wifi desconectar corta el Wi-Fi y no lo reintenta hasta wifi conectar (igual: desconectar)");
  Serial.println("  token hv_...     token de la vivienda");
  Serial.println("  servidor URL     ej. http://dominio:8080 o https://dominio");
  Serial.println("  vivienda ID      solo con el token global antiguo");
  Serial.println("  emparejar        abre 2 min para enlazar C3 (emparejar cancelar); igual que BOOT 3 s");
  Serial.println("  nodos            lista los C3 emparejados");
  Serial.println("  olvidarnodos     borra todos los emparejamientos");
  Serial.println("  llave nueva      genera la llave de cifrado (tambien: mostrar, borrar, o 32 digitos hex)");
  Serial.println("  ver              muestra la configuracion");
  Serial.println("  borrar           borra todo lo guardado y reinicia");
  Serial.println("  reiniciar");
}

// comandos del Monitor Serie
void ejecutarComando(String linea) {
  linea.trim();
  if (linea.length() == 0) return;
  int esp = linea.indexOf(' ');
  String cmd = (esp < 0) ? linea : linea.substring(0, esp);
  String arg = (esp < 0) ? String("") : linea.substring(esp + 1);
  cmd.toLowerCase();
  arg.trim();

  if (cmd == "desconectar") {
    desconectarWiFi();
  } else if (cmd == "wifi" && arg.equalsIgnoreCase("desconectar")) {
    desconectarWiFi();
  } else if (cmd == "wifi" && arg.equalsIgnoreCase("conectar")) {
    reconectarWiFi();
  } else if (cmd == "wifi") {
    if (arg.length() == 0) { Serial.println("Uso: wifi NOMBRE_DE_LA_RED  (o: wifi desconectar / wifi conectar)"); return; }
    cfgSsid = arg;
    prefs.putString("ssid", cfgSsid);
    Serial.println("Red guardada. Ahora escribe: clave TU_PASSWORD");
  } else if (cmd == "clave") {
    cfgClave = arg;
    prefs.putString("clave", cfgClave);
    Serial.println("Clave guardada.");
    reconectarWiFi();
  } else if (cmd == "conectar") {
    reconectarWiFi();
  } else if (cmd == "token") {
    if (arg.length() == 0) { Serial.println("Uso: token hv_..."); return; }
    cfgToken = arg;
    prefs.putString("token", cfgToken);
    Serial.println("Token guardado.");
  } else if (cmd == "servidor") {
    while (arg.endsWith("/")) arg.remove(arg.length() - 1);
    if (!arg.startsWith("http://") && !arg.startsWith("https://")) {
      Serial.println("Uso: servidor http://dominio:8080  (o https://dominio)");
      return;
    }
    cfgServidor = arg;
    prefs.putString("servidor", cfgServidor);
    Serial.print("Servidor guardado: ");
    Serial.println(cfgServidor);
    if (WiFi.status() == WL_CONNECTED) sincronizarHora();
  } else if (cmd == "vivienda") {
    if (arg.length() == 0) { Serial.println("Uso: vivienda ID"); return; }
    cfgVivienda = arg;
    prefs.putString("vivienda", cfgVivienda);
    Serial.println("Vivienda guardada.");
  } else if (cmd == "emparejar") {
    if (arg == "cancelar") { emparejando = false; Serial.println("[Emparejar] Cerrado."); }
    else abrirEmparejamiento(DURACION_EMPAREJAR_MS);
  } else if (cmd == "nodos") {
    if (numPareados == 0) Serial.println("Sin nodos emparejados.");
    for (int i = 0; i < numPareados; i++) Serial.println(macATexto(pareados[i]));
  } else if (cmd == "olvidarnodos") {
    for (int i = 0; i < numPareados; i++) {
      if (esp_now_is_peer_exist(pareados[i])) esp_now_del_peer(pareados[i]);
    }
    numPareados = 0;
    guardarNodos();
    Serial.println("Emparejamientos borrados.");
  } else if (cmd == "llave") {
    String a = arg; a.toLowerCase();
    if (a == "nueva") {
      uint8_t k[16];
      esp_fill_random(k, 16);
      char t[33];
      for (int i = 0; i < 16; i++) snprintf(t + 2 * i, 3, "%02x", k[i]);
      prefs.putBytes("llave", k, 16);
      Serial.println("Llave nueva guardada.");
      Serial.print("Llave: "); Serial.println(t);
      Serial.println("Reiniciando. Los C3 con la llave vieja: escribe fabrica en cada uno. Aqui: olvidarnodos y manten BOOT 3 s.");
      delay(300);
      ESP.restart();
    } else if (a == "mostrar") {
      String h = llaveComoHex();
      if (h.length()) { Serial.print("Llave: "); Serial.println(h); }
      else Serial.println("No hay llave guardada.");
    } else if (a == "borrar") {
      prefs.remove("llave");
      Serial.println("Llave borrada. Reiniciando (quedara sin cifrar).");
      delay(300);
      ESP.restart();
    } else if (guardarLlaveHex(a)) {
      Serial.println("Llave guardada. Reiniciando.");
      delay(300);
      ESP.restart();
    } else {
      Serial.println("Uso: llave nueva | llave mostrar | llave 32_digitos_hex | llave borrar");
    }
  } else if (cmd == "ver") {
    mostrarConfig();
  } else if (cmd == "borrar") {
    prefs.clear();
    Serial.println("Todo borrado. Reiniciando.");
    delay(300);
    ESP.restart();
  } else if (cmd == "reiniciar") {
    ESP.restart();
  } else if (cmd == "ayuda" || cmd == "help" || cmd == "?") {
    mostrarAyuda();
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
    } else if (lineaSerie.length() < 200) {
      lineaSerie += c;
    }
  }
}

void avisarConfigIncompleta() {
  static unsigned long t = 0;
  if (millis() - t < 30000) return;
  t = millis();
  if (cfgSsid.length() == 0) Serial.println("[Config] Falta la red. Escribe: wifi NOMBRE y despues clave PASSWORD");
  else if (cfgToken.length() == 0) Serial.println("[Config] Falta el token. Escribe: token hv_...");
}

//Con cifrado, cada C3 emparejado se registra como par cifrado
void registrarPares() {
  if (!cifradoActivo) return;
  for (int i = 0; i < numPareados; i++) {
    if (esp_now_is_peer_exist(pareados[i])) continue;
    esp_now_peer_info_t par = {};
    memcpy(par.peer_addr, pareados[i], 6);
    par.channel = 0;
    par.ifidx = WIFI_IF_STA;
    par.encrypt = true;
    lmkDeNodo(pareados[i], par.lmk);
    if (esp_now_add_peer(&par) != ESP_OK) Serial.printf("[ESP-NOW] No se pudo registrar el nodo %d cifrado.\n", i + 1);
  }
}

// Inicia ESP-NOW con broadcast para emparejar y los pares ya guardados
void iniciarEspNow() {
  imprimirMac("[MAC] Esta placa (concentrador): ");

  if (esp_now_init() != ESP_OK) {
    Serial.println("[ESP-NOW] No se pudo iniciar. No se recibiran nodos C3.");
    return;
  }
  if (cifradoActivo) esp_now_set_pmk(pmkDerivada);

  esp_now_peer_info_t bc = {};
  memcpy(bc.peer_addr, MAC_BROADCAST, 6);
  bc.channel = 0;
  bc.ifidx = WIFI_IF_STA;
  bc.encrypt = false;
  esp_now_add_peer(&bc);

  registrarPares();
  esp_now_register_recv_cb(alRecibirEspNow);
  Serial.println("[ESP-NOW] Escuchando nodos C3.");
}

// ---- Tareas ----
// Red: una sola tarea hace TODA la comunicacion con el backend, asi la conexion TLS queda
// abierta (el sondeo de /estado cada segundo la mantiene caliente) y la alarma sale sin
// handshake. Sirena: tarea aparte, para que ninguna espera de red congele el pin.
bool sacarParaRed(RegistroCola& reg, unsigned long& tEntrada) {
  if (salRedLeer == salRedEscribir) return false;
  reg = colaSalidaRed[salRedLeer].reg;
  tEntrada = colaSalidaRed[salRedLeer].tEntrada;
  __sync_synchronize();
  salRedLeer = (salRedLeer + 1) % CAP_SALIDA_RED;
  return true;
}

void tareaRed(void* arg) {
  for (;;) {
    atenderAlarmaUrgente();

    RegistroCola reg;
    unsigned long tEntrada = 0;
    if (sacarParaRed(reg, tEntrada)) {
      despacharRegistro(reg, tEntrada);
      continue;
    }

    if (redLista() && eventosPendientes() > 0) intentarVaciarBuffer();
    atenderLatidos();

    if (millis() - tUltimoEstado >= INTERVALO_ESTADO_MS) {
      tUltimoEstado = millis();
      consultarEstado();
    }
    vTaskDelay(pdMS_TO_TICKS(5));
  }
}

void tareaSalida(void* arg) {
  for (;;) {
    actualizarSalida();
    vTaskDelay(pdMS_TO_TICKS(10));
  }
}

void iniciarTareas() {
  xTaskCreate(tareaSalida, "salida", 4096, nullptr, 2, nullptr);
  xTaskCreate(tareaRed, "red", 12288, nullptr, 1, nullptr);
}

//arranque: pines, configuracion, llave, cola en flash y Wi-Fi
void setup() {
  Serial.begin(115200);
  delay(300);

  for (int i = 0; i < NUM_CONTACTOS; i++) {
    pinMode(contactos[i].pin, INPUT_PULLUP);
  }

  for (int i = 0; i < NUM_PIRS; i++) {
    pinMode(pirs[i].pin, INPUT);
  }
  pinMode(PIN_SALIDA, OUTPUT);
  digitalWrite(PIN_SALIDA, LOW);
  pinMode(PIN_LED_ESTADO, OUTPUT);
  digitalWrite(PIN_LED_ESTADO, LOW);
  pinMode(PIN_BOTON_EMPAREJAR, INPUT_PULLUP);

  for (int i = 0; i < NUM_CONTACTOS; i++) {
    contactos[i].estable = digitalRead(contactos[i].pin);
    contactos[i].previa  = contactos[i].estable;
  }

  idArranque = esp_random();
  cargarConfig();
  cargarLlave();
  if (!colaFlash.iniciar(&prefs)) Serial.println("[Cola] AVISO: no se pudo montar la flash. Se usara un buffer en RAM de " + String(CAPACIDAD_BUFFER) + " eventos (se pierde al reiniciar).");
  else if (colaFlash.pendientes() > 0) { Serial.print("[Cola] Hay "); Serial.print(colaFlash.pendientes()); Serial.println(" eventos guardados de antes del reinicio. Se enviaran al recuperar la red."); }

  Serial.println();
  Serial.println("==========================================");
  Serial.println(" Concentrador - Sistema de seguridad");
  Serial.print(" Nodo: "); Serial.println(NODO_ID);
  Serial.println(USAR_SENSORES_LOCALES ? " Sensores locales activos" : " Sensores locales: desactivados (los aportan los C3)");
  Serial.println("==========================================");

  if (NUM_PIRS > 0) {
    Serial.print("[PIR] Estabilizando el sensor durante ");
    Serial.print(PIR_ESTABILIZACION_MS / 1000);
    Serial.println(" s. Sus lecturas se ignoran hasta entonces.");
  }

  iniciarWiFi();
  mostrarConfig();
  if (numPareados == 0) abrirEmparejamiento(DURACION_EMPAREJAR_INICIAL_MS);
  else Serial.println("[Emparejar] Para agregar otro C3 manten BOOT 3 s o escribe emparejar.");
  Serial.println("Escribe ayuda para ver los comandos.");
  iniciarTareas();
}

// ciclo: sensores locales, paquetes de los C3, red, estado y salida
void loop() {
  atenderConsola();

  for (int i = 0; i < NUM_CONTACTOS; i++) {
    Contacto &c = contactos[i];
    int lectura = digitalRead(c.pin);

    if (lectura != c.previa) {
      c.tCambio = millis();
      c.previa = lectura;
    }

    if ((millis() - c.tCambio) > DEBOUNCE_MS && lectura != c.estable) {
      c.estable = lectura;

      int valor = (c.estable == HIGH) ? 1 : 0;
      tEntradaEvento = millis();
      procesarEvento("estado_puerta", c.zona, c.sensorId, NODO_ID, valor, valor == 1);
      tEntradaEvento = 0;
    }
  }

  if (NUM_PIRS > 0) {
    if (!pirListo) {

      if (millis() >= PIR_ESTABILIZACION_MS) {
        pirListo = true;
        for (int i = 0; i < NUM_PIRS; i++) {
          pirs[i].pulso = false;
          attachInterruptArg(digitalPinToInterrupt(pirs[i].pin), alDetectarPir,
                             (void*)(intptr_t)i, RISING);
          Serial.print("[PIR] ");
          Serial.print(pirs[i].sensorId);
          Serial.print(" listo en GPIO ");
          Serial.print(pirs[i].pin);
          Serial.print(". Lectura inicial: ");
          Serial.println(digitalRead(pirs[i].pin));
          pirs[i].previa = digitalRead(pirs[i].pin);
        }
      }
    } else {
      for (int i = 0; i < NUM_PIRS; i++) {
        Pir &p = pirs[i];

        int lect = digitalRead(p.pin);
        if (lect == HIGH && p.previa == LOW) p.pulso = true;
        p.previa = lect;
        if (!p.pulso) continue;
        p.pulso = false;
        Serial.print("[PIR] Pulso detectado en ");
        Serial.println(p.sensorId);

        if (p.tUltimo == 0 || millis() - p.tUltimo > BLOQUEO_PIR_MS) {
          p.tUltimo = millis();
          tEntradaEvento = millis();
          procesarEvento("movimiento", p.zona, p.sensorId, NODO_ID, 1, true);
          tEntradaEvento = 0;
        } else {
          Serial.println("   Ignorado por el bloqueo entre eventos de movimiento.");
        }
      }
    }
  }

  atenderRemotos();
  atenderEmparejamiento();
  atenderEntregaLlave();
  atenderBotonEmparejar();

  atenderWiFi();
  avisarConfigIncompleta();

  // la red (alarma, registros, estado, latidos) y la sirena corren en sus propias tareas
  delay(10);
}
