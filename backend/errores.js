const MODO_PRUEBAS = String(process.env.MODO_PRUEBAS || '').toLowerCase() === 'true';

// El texto del error puede revelar tablas o rutas: solo se devuelve con MODO_PRUEBAS=true
function detalleError(e) {
  console.error('Error interno:', e && e.message ? e.message : e);
  return MODO_PRUEBAS && e ? e.message : undefined;
}

module.exports = { detalleError };
