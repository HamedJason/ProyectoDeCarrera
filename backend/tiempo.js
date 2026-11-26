// Marca de tiempo real de un evento. El concentrador (ESP32) no tiene reloj de tiempo real: sincroniza la hora por
// NTP cuando hay Internet. Un evento que espera en su cola offline debe conservar CUANDO ocurrio, no cuando llego.
// El servidor no se fia ciegamente del reloj del dispositivo: una hora imposible (futuro o demasiado vieja) se descarta
// y se usa la de llegada, dejando constancia en origen_tiempo.

const MAX_ANTIGUEDAD_S = (Number(process.env.TIEMPO_MAX_ANTIGUEDAD_DIAS) || 30) * 86400;
const MAX_ADELANTO_S = 300;   // tolerancia a un reloj ligeramente adelantado
const ORIGENES_VALIDOS = ['dispositivo', 'reconstruido'];

// cuerpo: { ocurrido_unix?: segundos Unix, origen_tiempo?: 'dispositivo' | 'reconstruido' }
// Devuelve { fecha: Date | null, origen, nota } ; fecha null = usar la hora de llegada del servidor.
function resolverMarcaDeTiempo(cuerpo, ahoraMs = Date.now()) {
  const crudo = cuerpo && cuerpo.ocurrido_unix;
  if (crudo === undefined || crudo === null || crudo === '' || crudo === 0) {
    return { fecha: null, origen: 'servidor', nota: null };
  }
  const seg = Number(crudo);
  if (!Number.isFinite(seg) || !Number.isInteger(seg) || seg < 0) {
    return { fecha: null, origen: 'servidor', nota: 'hora_invalida' };
  }
  const ahoraS = Math.floor(ahoraMs / 1000);
  if (seg > ahoraS + MAX_ADELANTO_S) return { fecha: null, origen: 'servidor', nota: 'hora_en_el_futuro' };
  if (seg < ahoraS - MAX_ANTIGUEDAD_S) return { fecha: null, origen: 'servidor', nota: 'hora_demasiado_antigua' };
  const origen = ORIGENES_VALIDOS.includes(cuerpo.origen_tiempo) ? cuerpo.origen_tiempo : 'dispositivo';
  return { fecha: new Date(seg * 1000), origen, nota: null };
}

module.exports = { resolverMarcaDeTiempo, MAX_ADELANTO_S, MAX_ANTIGUEDAD_S };
