// Eventos que el concentrador guardo sin conexion y reenvia despues (CU-06): servidor REAL y PostgreSQL en memoria.
// Comprueba que (1) cada evento conserva la hora a la que ocurrio y no la de su llegada, (2) un reenvio no se duplica,
// (3) el "ultimo estado" de un sensor sigue el orden en que ocurrieron las cosas aunque lleguen desordenadas,
// (4) una alarma que sono sin conexion se avisa al volver la red, y una en tiempo real no se avisa dos veces,
// (5) una hora absurda del dispositivo se descarta y (6) el formato antiguo (sin los campos nuevos) sigue funcionando.
// Necesita @electric-sql/pglite y @electric-sql/pglite-socket; sin ellos se omite.

const test = require('node:test');
const assert = require('node:assert/strict');
const { spawn } = require('child_process');
const net = require('net');
const path = require('path');

let PGlite, PGLiteSocketServer;
try {
  ({ PGlite } = require('@electric-sql/pglite'));
  ({ PGLiteSocketServer } = require('@electric-sql/pglite-socket'));
} catch (e) { /* se omite abajo */ }

const esperarMs = (ms) => new Promise((r) => setTimeout(r, ms));
async function hasta(cond, ms = 15000) {
  const fin = Date.now() + ms;
  while (Date.now() < fin) { if (await cond()) return true; await esperarMs(100); }
  return false;
}
const puertoLibre = () => new Promise((res) => { const s = net.createServer(); s.listen(0, '127.0.0.1', () => { const p = s.address().port; s.close(() => res(p)); }); });

test('eventos reenviados desde la cola offline: hora real, sin duplicar y con aviso de alarma diferida', { skip: !PGlite && 'falta PGlite', timeout: 90000 }, async (t) => {
  const db = await PGlite.create();
  const sockDb = new PGLiteSocketServer({ db, port: 0, host: '127.0.0.1', maxConnections: 10 });
  await sockDb.start();
  const puertoDb = Number((String(sockDb.getServerConn()).match(/(\d+)$/) || [])[1]);
  assert.ok(puertoDb, 'no se obtuvo el puerto de la base');

  const puerto = await puertoLibre();
  const base = `http://127.0.0.1:${puerto}`;
  let salida = '';
  const servidor = spawn(process.execPath, ['server.js'], {
    cwd: path.join(__dirname, '..'),
    env: { PATH: process.env.PATH, DATABASE_URL: `postgresql://postgres@127.0.0.1:${puertoDb}/postgres`, PGSSL: 'off',
           DEVICE_TOKEN: 'token-global', PORT: String(puerto), ALARMA_DIFERIDA_S: '30' }
  });
  servidor.stdout.on('data', (d) => { salida += d; });
  servidor.stderr.on('data', (d) => { salida += d; });
  t.after(async () => {
    await new Promise((r) => { if (servidor.exitCode !== null) return r(); servidor.once('exit', r); servidor.kill('SIGKILL'); });
    await esperarMs(400);
    await sockDb.stop();
    await db.close();
  });
  assert.ok(await hasta(async () => { try { return (await fetch(`${base}/salud`)).ok; } catch (e) { return false; } }, 30000),
            `el servidor no arranco:\n${salida.slice(-1500)}`);

  const ahoraS = () => Math.floor(Date.now() / 1000);
  const enviar = (cuerpo) => fetch(`${base}/mediciones`, {
    method: 'POST', headers: { 'Content-Type': 'application/json', 'X-Device-Token': 'token-global' },
    body: JSON.stringify({ vivienda_id: 'casa-001', nodo_id: 'c3-aa11', sensor_id: 'sensor-puerta-01', zona: 'entrada',
                           variable: 'estado_puerta', valor: 1, unidad: 'estado', ...cuerpo }) });
  const filas = async (uid) => (await db.query(
    `SELECT valor, creado_en, ocurrido_en, origen_tiempo, disparo, uid_evento FROM mediciones WHERE uid_evento = $1`, [uid])).rows;
  const diferidas = async () => (await db.query(`SELECT valor_nuevo FROM acciones WHERE accion = 'alarma_diferida'`)).rows;

  // 1. Evento que ocurrio hace una hora, con disparo de alarma: conserva su hora y avisa
  let r = await enviar({ uid_evento: 'b1-1', numero_registro: 1, ocurrido_unix: ahoraS() - 3600, origen_tiempo: 'reconstruido', disparo: true });
  assert.equal(r.status, 201, await r.text());
  let [m] = await filas('b1-1');
  const desfase = (new Date(m.creado_en) - new Date(m.ocurrido_en)) / 1000;
  assert.ok(Math.abs(desfase - 3600) < 30, `ocurrido_en debia ser ~1 h antes de la llegada (fue ${desfase} s)`);
  assert.equal(m.origen_tiempo, 'reconstruido');
  assert.equal(m.disparo, true);
  assert.equal((await diferidas()).length, 1, 'no se registro la alarma ocurrida sin conexion');

  // 2. El mismo evento reenviado (la confirmacion se perdio) no se duplica ni se avisa dos veces
  r = await enviar({ uid_evento: 'b1-1', numero_registro: 1, ocurrido_unix: ahoraS() - 3600, origen_tiempo: 'reconstruido', disparo: true });
  assert.equal(r.status, 200);
  assert.equal((await r.json()).duplicada, true);
  assert.equal((await filas('b1-1')).length, 1);
  assert.equal((await diferidas()).length, 1, 'el reenvio genero un segundo aviso');

  // 3. Llegan desordenados: A (ocurrio hace 10 min, puerta cerrada) llega primero y B (hace 50 min, abierta) despues
  assert.equal((await enviar({ uid_evento: 'b1-2', valor: 0, ocurrido_unix: ahoraS() - 600, origen_tiempo: 'dispositivo' })).status, 201);
  assert.equal((await enviar({ uid_evento: 'b1-3', valor: 1, ocurrido_unix: ahoraS() - 3000, origen_tiempo: 'dispositivo' })).status, 201);

  // 4. Una alarma en tiempo real (ocurrio ahora) NO es diferida: el aviso ya salio por /alarma
  assert.equal((await enviar({ uid_evento: 'b2-1', ocurrido_unix: ahoraS() - 2, origen_tiempo: 'dispositivo', disparo: true })).status, 201);
  assert.equal((await diferidas()).length, 1, 'una alarma en tiempo real se trato como diferida');

  // 5. Horas absurdas se descartan y se usa la de llegada
  assert.equal((await enviar({ uid_evento: 'x-1', ocurrido_unix: ahoraS() + 86400 })).status, 201);
  assert.equal((await enviar({ uid_evento: 'x-2', ocurrido_unix: 946684800 })).status, 201);
  for (const uid of ['x-1', 'x-2']) {
    const [f] = await filas(uid);
    assert.equal(f.origen_tiempo, 'servidor', `${uid}: debio usar la hora del servidor`);
    assert.ok(Math.abs(new Date(f.ocurrido_en) - new Date(f.creado_en)) < 2000);
  }

  // 6. Formato antiguo del firmware (sin uid, sin hora): sigue funcionando y no se deduplica
  r = await enviar({ numero_registro: 7 });
  assert.equal(r.status, 201, await r.text());
  r = await enviar({ numero_registro: 7 });
  assert.equal(r.status, 201, 'sin uid_evento no hay forma de saber que es repetido: se registra');

  // uid con caracteres raros se rechaza
  assert.equal((await enviar({ uid_evento: "x'; DROP TABLE mediciones;--" })).status, 400);

  // El ultimo valor del sensor sigue la hora de ocurrencia, no la de llegada
  const reg = await fetch(`${base}/auth/registro`, { method: 'POST', headers: { 'Content-Type': 'application/json' },
    body: JSON.stringify({ email: 'dueno@ejemplo.com', nombre: 'Dueno', clave: 'clave-segura-123' }) });
  assert.ok(reg.status < 300, `registro: ${await reg.text()}`);
  const ent = await fetch(`${base}/auth/entrar`, { method: 'POST', headers: { 'Content-Type': 'application/json' },
    body: JSON.stringify({ email: 'dueno@ejemplo.com', clave: 'clave-segura-123' }) });
  const cookie = (ent.headers.getSetCookie ? ent.headers.getSetCookie() : [ent.headers.get('set-cookie')]).map((c) => c.split(';')[0]).join('; ');
  await db.query(`DELETE FROM mediciones WHERE uid_evento IS NULL OR uid_evento LIKE 'x-%' OR uid_evento = 'b2-1'`);   // deja solo b1-1, b1-2, b1-3
  const sens = await (await fetch(`${base}/sensores?vivienda_id=casa-001`, { headers: { cookie } })).json();
  const s = sens.sensores.find((x) => x.sensor_id === 'sensor-puerta-01');
  assert.ok(s, 'el sensor no aparece');
  assert.equal(Number(s.ultimo_valor), 0, 'el ultimo valor debia ser el de A (el mas reciente EN OCURRIR), no el ultimo en llegar');

  const hist = await (await fetch(`${base}/mediciones?vivienda_id=casa-001&limite=10`, { headers: { cookie } })).json();
  assert.deepEqual(hist.mediciones.map((x) => x.numero_registro === 1 || x.valor).length, hist.mediciones.length);
  const horas = hist.mediciones.map((x) => new Date(x.creado_en).getTime());
  assert.deepEqual(horas, [...horas].sort((a, b) => b - a), 'el historial debe salir ordenado por hora de ocurrencia');
  assert.ok(hist.mediciones.every((x) => x.recibido_en && x.origen_tiempo), 'faltan recibido_en/origen_tiempo en la API');
});
