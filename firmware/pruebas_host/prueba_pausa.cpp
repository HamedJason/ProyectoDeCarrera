// Pruebas en PC de la pausa de peticiones sin Internet (pausa_red.h). No necesita el ESP32.
// Compilar: ver correr.sh
#include <cstdio>
#include "../nodo_sensor/pausa_red.h"

static int fallos = 0, pruebas = 0;
#define VERIFICA(cond, msg) do { pruebas++; if (!(cond)) { fallos++; printf("  FALLO: %s (linea %d)\n", msg, __LINE__); } } while (0)

int main() {
  // sin fallos previos no hay pausa
  PausaRed p;
  VERIFICA(!p.enPausa(0), "al inicio no debe haber pausa");
  VERIFICA(!p.enPausa(123456), "sin iniciar nunca hay pausa");

  // una pausa de 15 s dura exactamente 15 s
  p.iniciar(1000, 15000);
  VERIFICA(p.enPausa(1000), "pausa activa al iniciarse");
  VERIFICA(p.enPausa(8000), "pausa activa a mitad");
  VERIFICA(p.enPausa(15999), "pausa activa un milisegundo antes del final");
  VERIFICA(!p.enPausa(16000), "la pausa termina a los 15 s");
  VERIFICA(!p.enPausa(16001), "tras terminar no vuelve a activarse");
  VERIFICA(!p.enPausa(5000), "una vez terminada no se reactiva ni con un reloj anterior");

  // una respuesta del servidor cancela la pausa
  p.iniciar(0, 15000);
  VERIFICA(p.enPausa(100), "pausa activa");
  p.limpiar();
  VERIFICA(!p.enPausa(200), "limpiar cancela la pausa");

  // desbordamiento de millis(): iniciar a 100 ms del final del contador
  PausaRed q;
  q.iniciar(0xFFFFFF9Cu, 15000);   // hasta = 14900 tras el desbordamiento
  VERIFICA(q.enPausa(0xFFFFFFFFu), "activa justo antes del desbordamiento");
  VERIFICA(q.enPausa(5000), "activa despues del desbordamiento");
  VERIFICA(q.enPausa(14899), "activa un ms antes del final tras el desbordamiento");
  VERIFICA(!q.enPausa(14900), "termina a los 15 s aunque el contador se desborde");

  // clasificacion de codigos: solo 'sin respuesta' pausa
  VERIFICA(fallaDeRed(-1), "conexion rechazada pausa");
  VERIFICA(fallaDeRed(-11), "tiempo agotado pausa");
  VERIFICA(fallaDeRed(0), "codigo 0 pausa");
  VERIFICA(!fallaDeRed(200), "200 no pausa");
  VERIFICA(!fallaDeRed(201), "201 no pausa");
  VERIFICA(!fallaDeRed(401), "401 no pausa: el servidor contesto");
  VERIFICA(!fallaDeRed(500), "500 no pausa: el servidor contesto");

  printf("%d pruebas, %d fallos\n", pruebas, fallos);
  return fallos ? 1 : 0;
}
