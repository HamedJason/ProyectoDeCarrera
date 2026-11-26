// Conexion a PostgreSQL con una sola cadena (DATABASE_URL).

// Carga .env solo en desarrollo local; en un servidor las variables ya vienen inyectadas.
require('dotenv').config();

const { Pool } = require('pg');
const { migrar } = require('./migraciones');

if (!process.env.DATABASE_URL) {
  console.warn('Advertencia: DATABASE_URL no esta definida. Revisa el archivo .env');
}

// TLS condicional: los proveedores en la nube exigen conexion cifrada con certificados que no se verifican
// por cadena; un PostgreSQL local normalmente no tiene TLS, y forzarlo impediria probar en la computadora propia.
const urlBd = process.env.DATABASE_URL || '';
const esLocal = urlBd.includes('localhost') || urlBd.includes('127.0.0.1') || urlBd.includes('@/');
const usarSsl = !esLocal && process.env.PGSSL !== 'off';

const pool = new Pool({
  connectionString: urlBd,
  ssl: usarSsl ? { rejectUnauthorized: false } : false
});

// Aplica las migraciones pendientes al arrancar (ver migraciones.js). Mantiene el nombre antiguo para server.js.
async function inicializarEsquema() {
  return migrar(pool);
}

module.exports = { pool, inicializarEsquema };
