// Pruebas del sistema de migraciones versionadas (migraciones.js) contra PostgreSQL en memoria (PGlite).
// Cubre lo que importa para no perder datos: una base nueva, una base ya existente (la de produccion, creada con
// el antiguo schema.sql), una migracion que falla a medias, un archivo editado despues de aplicarse y una base de
// una version futura. Necesita @electric-sql/pglite y @electric-sql/pglite-socket; sin ellos se omite.

const test = require('node:test');
const assert = require('node:assert/strict');
const fs = require('fs');
const os = require('os');
const path = require('path');
const { Pool } = require('pg');
const { migrar, leerMigraciones, DIR_POR_OMISION } = require('../migraciones');

let PGlite, PGLiteSocketServer;
try {
  ({ PGlite } = require('@electric-sql/pglite'));
  ({ PGLiteSocketServer } = require('@electric-sql/pglite-socket'));
} catch (e) { /* se omite abajo */ }

async function baseNueva() {
  const db = await PGlite.create();
  const sock = new PGLiteSocketServer({ db, port: 0, host: '127.0.0.1', maxConnections: 10 });
  await sock.start();
  const puerto = Number((String(sock.getServerConn()).match(/(\d+)$/) || [])[1]);
  const pool = new Pool({ connectionString: `postgresql://postgres@127.0.0.1:${puerto}/postgres`, max: 3 });
  return { db, pool, cerrar: async () => { await pool.end(); await sock.stop(); await db.close(); } };
}
const callar = { log: () => {} };
const existe = async (pool, tabla) => (await pool.query('SELECT to_regclass($1) AS t', [tabla])).rows[0].t !== null;

test('las migraciones del repositorio tienen versiones consecutivas y nombres validos', () => {
  const ms = leerMigraciones(DIR_POR_OMISION);
  assert.ok(ms.length >= 3);
  ms.forEach((m, i) => assert.equal(m.version, i + 1, `falta o sobra una version antes de ${m.archivo}`));
});

test('base nueva: aplica todo en orden, lo registra y una segunda vez no hace nada', { skip: !PGlite && 'falta PGlite' }, async (t) => {
  const b = await baseNueva();
  t.after(b.cerrar);
  const n = leerMigraciones(DIR_POR_OMISION).length;

  const aplicadas = await migrar(b.pool, callar);
  assert.equal(aplicadas.length, n);
  for (const tabla of ['mediciones', 'estado_vivienda', 'acciones', 'sensores', 'viviendas', 'schema_migraciones']) {
    assert.ok(await existe(b.pool, tabla), `falta la tabla ${tabla}`);
  }
  const reg = (await b.pool.query('SELECT version, checksum FROM schema_migraciones ORDER BY version')).rows;
  assert.equal(reg.length, n);
  assert.ok(reg.every((f) => /^[0-9a-f]{64}$/.test(f.checksum)));

  assert.deepEqual(await migrar(b.pool, callar), [], 'la segunda ejecucion debio ser un no-op');
  const cols = (await b.pool.query(`SELECT column_name FROM information_schema.columns WHERE table_name = 'mediciones'`)).rows.map((r) => r.column_name);
  for (const c of ['ocurrido_en', 'origen_tiempo', 'uid_evento', 'disparo']) assert.ok(cols.includes(c), `mediciones sin ${c}`);
});

test('base existente (creada con el antiguo schema.sql): se adopta sin perder datos y se rellena ocurrido_en', { skip: !PGlite && 'falta PGlite' }, async (t) => {
  const b = await baseNueva();
  t.after(b.cerrar);
  // Estado de produccion antes de este sistema: el esquema de siempre, con datos y sin schema_migraciones
  await b.pool.query(fs.readFileSync(path.join(DIR_POR_OMISION, '001_esquema_inicial.sql'), 'utf8'));
  await b.pool.query(`INSERT INTO mediciones (vivienda_id, nodo_id, sensor_id, variable, valor, creado_en)
                      VALUES ('casa-001', 'hub-01', 'sensor-puerta-01', 'estado_puerta', 1, '2026-11-01 10:00:00+00')`);
  await b.pool.query(`INSERT INTO estado_vivienda (vivienda_id, armado) VALUES ('casa-001', true)`);
  assert.equal(await existe(b.pool, 'schema_migraciones'), false);

  const aplicadas = await migrar(b.pool, callar);
  assert.deepEqual(aplicadas, leerMigraciones(DIR_POR_OMISION).map((m) => m.version));

  const m = (await b.pool.query(`SELECT valor, creado_en, ocurrido_en, origen_tiempo, disparo, uid_evento FROM mediciones`)).rows;
  assert.equal(m.length, 1, 'se perdio la medicion existente');
  assert.equal(new Date(m[0].ocurrido_en).getTime(), new Date(m[0].creado_en).getTime(), 'ocurrido_en no se relleno con la llegada');
  assert.equal(m[0].origen_tiempo, 'servidor');
  assert.equal(m[0].disparo, false);
  assert.equal(m[0].uid_evento, null);
  assert.equal((await b.pool.query(`SELECT armado FROM estado_vivienda`)).rows[0].armado, true, 'se perdio el estado de armado');
});

test('una migracion que falla a la mitad se revierte completa y las anteriores quedan registradas', { skip: !PGlite && 'falta PGlite' }, async (t) => {
  const b = await baseNueva();
  t.after(b.cerrar);
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), 'migr-'));
  t.after(() => fs.rmSync(dir, { recursive: true, force: true }));
  fs.writeFileSync(path.join(dir, '001_base.sql'), 'CREATE TABLE a (id INT PRIMARY KEY);');
  fs.writeFileSync(path.join(dir, '002_mala.sql'), 'CREATE TABLE b (id INT); INSERT INTO a VALUES (1); SELECT 1/0;');

  await assert.rejects(() => migrar(b.pool, { dir, ...callar }), /002_mala\.sql.*revirtio/);
  assert.ok(await existe(b.pool, 'a'), 'la 001 debio quedar aplicada');
  assert.equal(await existe(b.pool, 'b'), false, 'la tabla b quedo a medias: no hubo rollback');
  assert.equal((await b.pool.query('SELECT count(*)::int AS n FROM a')).rows[0].n, 0, 'el INSERT de la migracion fallida no se revirtio');
  assert.deepEqual((await b.pool.query('SELECT version FROM schema_migraciones ORDER BY 1')).rows.map((r) => r.version), [1]);

  // Se corrige con un archivo nuevo; la mala se reemplaza antes de haberse aplicado, asi que esta permitido
  fs.writeFileSync(path.join(dir, '002_mala.sql'), 'CREATE TABLE b (id INT);');
  assert.deepEqual(await migrar(b.pool, { dir, ...callar }), [2]);
});

test('editar una migracion ya aplicada se detecta y se aborta', { skip: !PGlite && 'falta PGlite' }, async (t) => {
  const b = await baseNueva();
  t.after(b.cerrar);
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), 'migr-'));
  t.after(() => fs.rmSync(dir, { recursive: true, force: true }));
  fs.writeFileSync(path.join(dir, '001_base.sql'), 'CREATE TABLE a (id INT);');
  await migrar(b.pool, { dir, ...callar });
  fs.writeFileSync(path.join(dir, '001_base.sql'), 'CREATE TABLE a (id INT, extra TEXT);');
  await assert.rejects(() => migrar(b.pool, { dir, ...callar }), /su contenido cambio/);
});

test('una base con una migracion que el codigo no conoce (version futura) no se toca', { skip: !PGlite && 'falta PGlite' }, async (t) => {
  const b = await baseNueva();
  t.after(b.cerrar);
  await migrar(b.pool, callar);
  await b.pool.query(`INSERT INTO schema_migraciones (version, nombre, checksum) VALUES (99, 'del_futuro', 'x')`);
  await assert.rejects(() => migrar(b.pool, callar), /no conoce/);
});

// PGlite atiende todas las conexiones como una sola sesion, y los bloqueos asesores de una misma sesion no se excluyen
// entre si; por eso esta prueba solo es valida contra un PostgreSQL real. Se activa con PG_PRUEBAS_URL, por ejemplo:
//   PG_PRUEBAS_URL=postgresql://postgres@127.0.0.1:5432/postgres node --test test/migraciones.test.js
test('dos arranques simultaneos (dos instancias) no aplican dos veces ni chocan', { skip: !process.env.PG_PRUEBAS_URL && 'define PG_PRUEBAS_URL (PostgreSQL real)' }, async (t) => {
  const admin = new Pool({ connectionString: process.env.PG_PRUEBAS_URL, max: 1 });
  const nombre = `prueba_migr_${process.pid}`;
  await admin.query(`DROP DATABASE IF EXISTS ${nombre}`);
  await admin.query(`CREATE DATABASE ${nombre}`);
  const url = new URL(process.env.PG_PRUEBAS_URL);
  url.pathname = `/${nombre}`;
  const pool = new Pool({ connectionString: url.toString(), max: 4 });
  t.after(async () => { await pool.end(); await admin.query(`DROP DATABASE IF EXISTS ${nombre}`); await admin.end(); });

  const n = leerMigraciones(DIR_POR_OMISION).length;
  const [x, y, z] = await Promise.all([migrar(pool, callar), migrar(pool, callar), migrar(pool, callar)]);
  assert.equal(x.length + y.length + z.length, n, 'cada migracion debio aplicarse exactamente una vez');
  assert.equal((await pool.query('SELECT count(*)::int AS n FROM schema_migraciones')).rows[0].n, n);
});
