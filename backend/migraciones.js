// Migraciones versionadas de la base de datos.
//
// Cada cambio al esquema es un archivo migraciones/NNN_nombre.sql. Al arrancar, el servidor aplica en orden las que
// aun no estan registradas en la tabla schema_migraciones. Garantias:
//   - Cada migracion corre dentro de UNA transaccion: si falla, no queda a medias (ROLLBACK) y el servidor no arranca.
//   - Se guarda la huella SHA-256 de cada archivo aplicado; si alguien lo edita despues, se detecta y se aborta
//     (los cambios van en una migracion nueva, nunca reescribiendo una vieja).
//   - Un bloqueo asesor evita que dos instancias migren a la vez.
//   - Una base creada antes de este sistema (que usaba schema.sql idempotente) queda adoptada: la 001 es ese mismo
//     esquema, se re-aplica sin efecto y queda registrada como linea base.

const fs = require('fs');
const path = require('path');
const crypto = require('crypto');

const DIR_POR_OMISION = path.join(__dirname, 'migraciones');
const LLAVE_BLOQUEO = 727001;   // numero arbitrario y fijo para pg_advisory_lock

function leerMigraciones(dir) {
  const archivos = fs.readdirSync(dir).filter((f) => /^\d{3,}_[a-z0-9_]+\.sql$/i.test(f)).sort();
  const vistas = new Set();
  return archivos.map((archivo) => {
    const version = parseInt(archivo.slice(0, archivo.indexOf('_')), 10);
    if (vistas.has(version)) throw new Error(`Hay dos migraciones con la version ${version}.`);
    vistas.add(version);
    const sql = fs.readFileSync(path.join(dir, archivo), 'utf8');
    const checksum = crypto.createHash('sha256').update(sql.replace(/\r\n/g, '\n')).digest('hex');
    return { version, nombre: archivo.replace(/^\d+_/, '').replace(/\.sql$/i, ''), archivo, sql, checksum };
  });
}

// pool: un Pool de pg (o algo con connect()). Devuelve las versiones aplicadas en esta llamada.
async function migrar(pool, { dir = DIR_POR_OMISION, log = console.log } = {}) {
  const migraciones = leerMigraciones(dir);
  const cliente = await pool.connect();
  const aplicadasAhora = [];
  try {
    await cliente.query('SELECT pg_advisory_lock($1)', [LLAVE_BLOQUEO]);
    await cliente.query(`
      CREATE TABLE IF NOT EXISTS schema_migraciones (
        version     INTEGER     PRIMARY KEY,
        nombre      TEXT        NOT NULL,
        checksum    TEXT        NOT NULL,
        aplicada_en TIMESTAMPTZ NOT NULL DEFAULT NOW(),
        duracion_ms INTEGER
      )`);

    const previas = new Map((await cliente.query('SELECT version, nombre, checksum FROM schema_migraciones')).rows
      .map((f) => [f.version, f]));

    // Una base mas nueva que este codigo (por ejemplo tras volver a una version vieja) no se toca.
    const conocidas = new Set(migraciones.map((m) => m.version));
    for (const v of previas.keys()) {
      if (!conocidas.has(v)) throw new Error(`La base tiene la migracion ${v}, que este codigo no conoce. No se arranca para no dañarla.`);
    }

    for (const m of migraciones) {
      const ya = previas.get(m.version);
      if (ya) {
        if (ya.checksum !== m.checksum) {
          throw new Error(`La migracion ${m.archivo} ya estaba aplicada pero su contenido cambio. Los cambios van en una migracion nueva.`);
        }
        continue;
      }
      const t0 = Date.now();
      try {
        await cliente.query('BEGIN');
        await cliente.query(m.sql);
        await cliente.query(
          'INSERT INTO schema_migraciones (version, nombre, checksum, duracion_ms) VALUES ($1, $2, $3, $4)',
          [m.version, m.nombre, m.checksum, Date.now() - t0]);
        await cliente.query('COMMIT');
      } catch (e) {
        await cliente.query('ROLLBACK').catch(() => {});
        throw new Error(`Fallo la migracion ${m.archivo} (se revirtio completa): ${e.message}`);
      }
      aplicadasAhora.push(m.version);
      log(`Migracion ${m.archivo} aplicada.`);
    }
  } finally {
    await cliente.query('SELECT pg_advisory_unlock($1)', [LLAVE_BLOQUEO]).catch(() => {});
    cliente.release();
  }
  if (aplicadasAhora.length === 0) log('Esquema de base de datos al dia.');
  return aplicadasAhora;
}

module.exports = { migrar, leerMigraciones, DIR_POR_OMISION };
