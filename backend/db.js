require('dotenv').config();

const { Pool } = require('pg');
const { migrar } = require('./migraciones');

if (!process.env.DATABASE_URL) {
  console.warn('Advertencia: DATABASE_URL no esta definida. Revisa el archivo .env');
}

const urlBd = process.env.DATABASE_URL || '';
const esLocal = urlBd.includes('localhost') || urlBd.includes('127.0.0.1') || urlBd.includes('@/');
// TLS solo si la base no es local (en la nube se exige cifrado)
const usarSsl = !esLocal && process.env.PGSSL !== 'off';

const pool = new Pool({
  connectionString: urlBd,
  ssl: usarSsl ? { rejectUnauthorized: false } : false
});

//aplica las migraciones pendientes al arrancar (ver migraciones.js)
async function inicializarEsquema() {
  return migrar(pool);
}

module.exports = { pool, inicializarEsquema };
