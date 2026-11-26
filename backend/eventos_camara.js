// Eventos de la camara (persona y movimiento via ONVIF): avisan y piden foto
const { pool } = require('./db');
const auth = require('./auth');
const { exigirMiembro } = auth;
const { MotorEventos } = require('./onvif/estados');
const { ServicioOnvif } = require('./onvif/servicio');
const { crearRegistroXml } = require('./onvif/registro_xml');

const num = (v, def) => (Number.isFinite(Number(v)) && Number(v) > 0 ? Number(v) : def);

//configuracion desde variables de entorno
function leerConfig(env = process.env) {
  const alertar = String(env.ONVIF_ALERTAR || 'persona').split(',').map((x) => x.trim()).filter(Boolean);
  return {
    activo: env.ONVIF_ACTIVO === '1' || env.ONVIF_ACTIVO === 'true',
    viviendaId: env.ONVIF_VIVIENDA_ID || '',
    camaraId: env.ONVIF_CAMARA_ID || 'mc210',
    host: env.ONVIF_HOST || '10.8.0.2',
    puerto: num(env.ONVIF_PUERTO, 2020),
    usuario: env.ONVIF_USUARIO || '',
    clave: env.ONVIF_CLAVE || '',
    cooldownPersonaMs: num(env.ONVIF_COOLDOWN_PERSONA_S, 60) * 1000,
    cooldownMovimientoMs: num(env.ONVIF_COOLDOWN_MOVIMIENTO_S, 120) * 1000,
    dedupMs: num(env.ONVIF_DEDUP_MS, 3000),
    ventanaSyncMs: num(env.ONVIF_VENTANA_SYNC_MS, 5000),
    suscripcionS: num(env.ONVIF_SUSCRIPCION_S, 60),
    esperaS: num(env.ONVIF_LONGPOLL_S, 20),
    alertar: alertar.filter((x) => ['persona', 'movimiento'].includes(x)),
    sirena: String(env.ONVIF_SIRENA || '').split(',').map((x) => x.trim()).filter((x) => ['persona', 'movimiento'].includes(x)),
    sirenaS: num(env.ONVIF_SIRENA_S, 30),
    retardoSalidaS: Number.isFinite(Number(env.ONVIF_RETARDO_SALIDA_S)) && Number(env.ONVIF_RETARDO_SALIDA_S) >= 0 && env.ONVIF_RETARDO_SALIDA_S !== ''
      ? Number(env.ONVIF_RETARDO_SALIDA_S) : 60,
    soloArmado: !(env.ONVIF_SOLO_ARMADO === '0' || env.ONVIF_SOLO_ARMADO === 'false'),
    logXml: env.ONVIF_LOG_XML || '',
    diasEventos: num(env.ONVIF_EVENTOS_DIAS, 30)
  };
}

// textos del aviso por tipo; un movimiento suelto no suena la alarma, solo avisa
const TEXTOS = {
  persona: { titulo: 'Persona detectada', cuerpo: 'La camara detecto una persona', etiquetas: ['bust_in_silhouette'] },
  movimiento: { titulo: 'Movimiento detectado', cuerpo: 'La camara detecto movimiento', etiquetas: ['eyes'],

                sugerencia: 'Abre la app para ver la camara y revisar si es algo serio.' }
};

let servicio = null;
let cfgActual = null;

//Recibe del backend lo que necesita para avisar y pedir la foto, sin depender de server.js
function iniciar({ notificar, solicitarFoto, activarAlarma = null, config = leerConfig(), consulta = pool }) {
  cfgActual = config;
  if (!config.activo) {
    console.log('Eventos ONVIF desactivados (ONVIF_ACTIVO no es 1).');
    return null;
  }
  const faltan = ['viviendaId', 'usuario', 'clave'].filter((k) => !config[k]);
  if (faltan.length) {
    console.warn(`Eventos ONVIF activados pero faltan: ${faltan.map((k) => ({ viviendaId: 'ONVIF_VIVIENDA_ID', usuario: 'ONVIF_USUARIO', clave: 'ONVIF_CLAVE' }[k])).join(', ')}. No se inicia.`);
    return null;
  }

  const ultimoEvento = new Map();

  const motor = new MotorEventos({
    cooldownPersonaMs: config.cooldownPersonaMs,
    cooldownMovimientoMs: config.cooldownMovimientoMs,
    dedupMs: config.dedupMs,
    ventanaSyncMs: config.ventanaSyncMs,

    alEvento: (e) => {
      const p = consulta.query(
        `INSERT INTO eventos_camara (vivienda_id, camara_id, detector, valor, transicion, topic, regla, fuente, utc_camara)
         VALUES ($1, $2, $3, $4, $5, $6, $7, $8, $9) RETURNING id`,
        [config.viviendaId, e.camaraId, e.detector, e.valor, e.transicion, e.topic || null, e.regla || null, e.fuente || null,
         e.utc && !Number.isNaN(Date.parse(e.utc)) ? new Date(e.utc) : null]
      ).then((r) => r.rows[0].id).catch((err) => { console.error('No se pudo guardar el evento de la camara:', err.message); return null; });

      if (e.transicion === 'subida') ultimoEvento.set(`${e.camaraId}|${e.detector}`, p);
      console.log(`[onvif] ${e.detector} ${e.transicion} (${e.regla || e.topic || ''})`);
    },

    alAlerta: (a) => {
      decidirAviso(a).catch((err) => console.error('[onvif] Error al avisar de una deteccion:', err.message));
    },

    alDiagnostico: (d) => {

      if (['cooldown', 'movimiento_cubierto_por_persona', 'movimiento_absorbido_por_persona', 'ignorado_formato'].includes(d.tipo)) {
        console.log(`[onvif] ${d.tipo}${d.detector ? ` (${d.detector})` : ''}`);
      }
    }
  });

  async function marcarAlerta(a, nota, alerta = nota === null) {
    const id = await ultimoEvento.get(`${a.camaraId}|${a.detector}`);
    if (id) await consulta.query('UPDATE eventos_camara SET alerta = $2, nota = $3 WHERE id = $1', [id, alerta, nota]);
  }

  async function decidirAviso(a) {

    const suena = Boolean(activarAlarma) && (config.sirena.includes(a.detector) || (a.detector === 'persona' && config.sirena.includes('movimiento')));
    if (!suena && !config.alertar.includes(a.detector)) { await marcarAlerta(a, 'solo registrado por la politica'); return; }
    if (suena || config.soloArmado) {
      const r = await consulta.query('SELECT armado FROM estado_vivienda WHERE vivienda_id = $1', [config.viviendaId]);
      if (!r.rowCount || !r.rows[0].armado) { await marcarAlerta(a, 'sistema desarmado'); return; }
    }
    if (config.retardoSalidaS > 0) {
      const r = await consulta.query(
        `SELECT 1 FROM acciones WHERE vivienda_id = $1 AND accion = 'armar' AND valor_nuevo = 'true'
            AND creado_en > NOW() - ($2 || ' seconds')::interval LIMIT 1`, [config.viviendaId, String(config.retardoSalidaS)]);
      if (r.rowCount) { await marcarAlerta(a, 'retardo de salida'); return; }
    }
    const t = TEXTOS[a.detector];
    if (suena) {
      const r = await activarAlarma(config.viviendaId, t.cuerpo, config.sirenaS);
      if (r && r.avisado) await marcarAlerta(a, 'activo la alarma', true);
      else await marcarAlerta(a, (r && r.nota) || 'no se activo la alarma', false);
      return;
    }
    notificar(config.viviendaId, t.titulo, t.sugerencia ? `${t.cuerpo}. ${t.sugerencia}` : `${t.cuerpo}.`, 4, t.etiquetas);

    solicitarFoto(config.viviendaId, t.cuerpo, null, { usuario: 'evento' });
    await marcarAlerta(a, null);
  }

  servicio = new ServicioOnvif({
    camaraId: config.camaraId, host: config.host, puerto: config.puerto, usuario: config.usuario, clave: config.clave,
    suscripcionS: config.suscripcionS, esperaS: config.esperaS,
    registroXml: crearRegistroXml(config.logXml, { secretos: [config.clave] })
  }, {
    motor,
    log: (nivel, msg) => (nivel === 'info' ? console.log : nivel === 'error' ? console.error : console.warn)(`[onvif] ${msg}`)
  });
  servicio.iniciar();

  const limpiar = () => consulta.query(`DELETE FROM eventos_camara WHERE creado_en < NOW() - ($1 || ' days')::interval`, [String(config.diasEventos)])
    .catch((e) => console.error('[onvif] No se pudieron limpiar los eventos antiguos:', e.message));
  limpiar();
  setInterval(limpiar, 3600000).unref();

  console.log(`Eventos ONVIF activos: camara "${config.camaraId}" en ${config.host}:${config.puerto}, vivienda "${config.viviendaId}". ` +
    `Avisan: ${config.alertar.join(', ') || 'nada'}${config.soloArmado ? ' (solo con el sistema armado)' : ''}. ` +
    `Sirena: ${activarAlarma && config.sirena.length ? `${config.sirena.join(', ')} durante ${config.sirenaS} s` : 'no'}. Retardo de salida: ${config.retardoSalidaS} s.`);
  return servicio;
}

// Rutas para consultar eventos y estado de la deteccion
function montarRutas(app) {
  app.get('/camara/eventos', async (req, res) => {
    const viviendaId = req.query.vivienda_id;
    const limite = Math.min(Number(req.query.limite) || 50, 200);
    if (!(await exigirMiembro(req, res, viviendaId))) return;
    try {
      const r = await pool.query(
        `SELECT id, camara_id, detector, valor, transicion, alerta, nota, creado_en FROM eventos_camara
          WHERE vivienda_id = $1 ORDER BY creado_en DESC LIMIT $2`, [viviendaId, limite]);
      res.json({ ok: true, total: r.rowCount, eventos: r.rows });
    } catch (e) {
      res.status(500).json({ ok: false, mensaje: 'No se pudieron consultar los eventos.', detalle: e.message });
    }
  });

  app.get('/camara/deteccion', async (req, res) => {
    const viviendaId = req.query.vivienda_id;
    if (!(await exigirMiembro(req, res, viviendaId))) return;
    if (!servicio || !cfgActual || cfgActual.viviendaId !== viviendaId) {
      return res.json({ ok: true, activa: false });
    }
    const e = servicio.estado();
    res.json({
      ok: true, activa: true, conectado: e.conectado,
      persona: e.motor.persona, movimiento: e.motor.movimiento,
      ultimo_mensaje: e.ultimoMensajeMs ? new Date(e.ultimoMensajeMs).toISOString() : null,
      reconexiones: Math.max(0, e.conexiones - 1), errores: e.errores,
      politica: { alertar: cfgActual.alertar, sirena: cfgActual.sirena, sirena_s: cfgActual.sirenaS, retardo_salida_s: cfgActual.retardoSalidaS }
    });
  });
}

module.exports = { iniciar, montarRutas, leerConfig };
