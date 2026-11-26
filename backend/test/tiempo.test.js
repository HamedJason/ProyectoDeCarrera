// Prueba de la marca de tiempo real de los eventos (tiempo.js): que hora se acepta y cual se descarta.

const test = require('node:test');
const assert = require('node:assert/strict');
const { resolverMarcaDeTiempo } = require('../tiempo');

const AHORA = Date.UTC(2026, 10, 17, 12, 0, 0);   // 17 nov 2026 12:00 UTC
const s = (ms) => Math.floor(ms / 1000);

test('sin hora del dispositivo se usa la del servidor', () => {
  assert.deepEqual(resolverMarcaDeTiempo({}, AHORA), { fecha: null, origen: 'servidor', nota: null });
  assert.equal(resolverMarcaDeTiempo({ ocurrido_unix: 0 }, AHORA).origen, 'servidor');
  assert.equal(resolverMarcaDeTiempo(null, AHORA).origen, 'servidor');
});

test('una hora del pasado reciente se acepta como "dispositivo" y conserva el instante', () => {
  const hace2h = s(AHORA) - 7200;
  const r = resolverMarcaDeTiempo({ ocurrido_unix: hace2h }, AHORA);
  assert.equal(r.origen, 'dispositivo');
  assert.equal(r.fecha.getTime(), hace2h * 1000);
});

test('una hora reconstruida conserva su origen', () => {
  const r = resolverMarcaDeTiempo({ ocurrido_unix: s(AHORA) - 60, origen_tiempo: 'reconstruido' }, AHORA);
  assert.equal(r.origen, 'reconstruido');
});

test('un origen inventado no se acepta: se trata como dispositivo', () => {
  const r = resolverMarcaDeTiempo({ ocurrido_unix: s(AHORA) - 60, origen_tiempo: 'servidor' }, AHORA);
  assert.equal(r.origen, 'dispositivo');
});

test('una hora en el futuro se descarta, pero se tolera un reloj adelantado unos minutos', () => {
  assert.equal(resolverMarcaDeTiempo({ ocurrido_unix: s(AHORA) + 3600 }, AHORA).nota, 'hora_en_el_futuro');
  assert.equal(resolverMarcaDeTiempo({ ocurrido_unix: s(AHORA) + 3600 }, AHORA).fecha, null);
  assert.ok(resolverMarcaDeTiempo({ ocurrido_unix: s(AHORA) + 120 }, AHORA).fecha, 'dos minutos de adelanto se toleran');
});

test('una hora demasiado antigua se descarta (reloj sin sincronizar, p. ej. 1970 o 2000)', () => {
  assert.equal(resolverMarcaDeTiempo({ ocurrido_unix: 946684800 }, AHORA).nota, 'hora_demasiado_antigua');
  assert.equal(resolverMarcaDeTiempo({ ocurrido_unix: s(AHORA) - 40 * 86400 }, AHORA).fecha, null);
  assert.ok(resolverMarcaDeTiempo({ ocurrido_unix: s(AHORA) - 10 * 86400 }, AHORA).fecha);
});

test('valores que no son enteros no pasan', () => {
  for (const malo of ['hola', -5, 1.5, NaN, {}, []]) {
    const r = resolverMarcaDeTiempo({ ocurrido_unix: malo }, AHORA);
    assert.equal(r.fecha, null, `se acepto ${JSON.stringify(malo)}`);
  }
});
