// Una alarma del concentrador que quedo "activa" (por ejemplo, se reinicio con la sirena sonando) no debe
// impedir que la alarma siguiente avise. Servidor REAL con PGlite; sin ellos se omite.

const test = require('node:test');
const assert = require('node:assert/strict');
const { spawn } = require('child_process');
const fs = require('fs');
const os = require('os');
const path = require('path');
const net = require('net');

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

test('alarma nueva sobre una alarma huerfana: se vuelve a avisar; un reintento seguido no duplica', { skip: !PGlite && 'falta PGlite', timeout: 90000 }, async (t) => {
  const db = await PGlite.create();
  const sockDb = new PGLiteSocketServer({ db, port: 0, host: '127.0.0.1', maxConnections: 10 });
  await sockDb.start();
  const puertoDb = Number((String(sockDb.getServerConn()).match(/(\d+)$/) || [])[1]);
  const dirFotos = fs.mkdtempSync(path.join(os.tmpdir(), 'fotos-huerfana-'));
  const puerto = await puertoLibre();
  const base = `http://127.0.0.1:${puerto}`;
  let salida = '';
  const servidor = spawn(process.execPath, ['server.js'], {
    cwd: path.join(__dirname, '..'),
    env: {
      PATH: process.env.PATH, DATABASE_URL: `postgresql://postgres@127.0.0.1:${puertoDb}/postgres`, PGSSL: 'off',
      DEVICE_TOKEN: 'token-global', PORT: String(puerto), FOTOS_DIR: dirFotos, FOTOS_MIN_LIBRE_MB: '1'
    }
  });
  servidor.stdout.on('data', (d) => { salida += d; });
  servidor.stderr.on('data', (d) => { salida += d; });
  t.after(async () => {
    servidor.kill('SIGKILL'); await esperarMs(600); await sockDb.stop(); await db.close();
    fs.rmSync(dirFotos, { recursive: true, force: true });
  });

  const avisos = async () => (await db.query(`SELECT COUNT(*)::int AS n FROM acciones WHERE vivienda_id = 'casa-001' AND accion = 'alarma_activada'`)).rows[0].n;
  const alarma = (activa) => fetch(`${base}/alarma`, { method: 'POST',
    headers: { 'Content-Type': 'application/json', 'X-Device-Token': 'token-global' },
    body: JSON.stringify({ vivienda_id: 'casa-001', nodo_id: 'c3-test', activa, motivo: 'puerta', zona: 'sala', sensor_id: 's1' }) });

  assert.ok(await hasta(async () => { try { return (await fetch(`${base}/salud`)).ok; } catch (e) { return false; } }, 30000), `no arranco:\n${salida.slice(-1500)}`);
  await db.query(`INSERT INTO viviendas (id, nombre) VALUES ('casa-001', 'Casa 001') ON CONFLICT DO NOTHING`);
  await db.query(`INSERT INTO estado_vivienda (vivienda_id, armado) VALUES ('casa-001', true) ON CONFLICT (vivienda_id) DO UPDATE SET armado = true`);

  assert.equal((await alarma(true)).status, 200);
  assert.equal(await avisos(), 1, 'la primera alarma debe quedar registrada');

  // Reintento inmediato (la respuesta se perdio): no se duplica
  assert.equal((await alarma(true)).status, 200);
  assert.equal(await avisos(), 1, 'un reintento seguido no debe duplicar el aviso');

  // La alarma quedo activa y sin cambios hace minutos: la siguiente es nueva y debe avisar
  await db.query(`UPDATE estado_vivienda SET actualizado_en = NOW() - INTERVAL '3 minutes' WHERE vivienda_id = 'casa-001'`);
  assert.equal((await alarma(true)).status, 200);
  assert.equal(await avisos(), 2, `la alarma nueva sobre una huerfana no aviso:\n${salida.slice(-1500)}`);
  assert.match(salida, /Alarma nueva sobre una alarma que habia quedado activa/);
});
