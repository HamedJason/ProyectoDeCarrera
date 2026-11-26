const DETECTORES = ['persona', 'movimiento'];

// Convierte los eventos crudos en alertas con enfriamiento entre ellas
class MotorEventos {

  constructor(opc = {}) {
    this.cooldownPersonaMs = opc.cooldownPersonaMs ?? 60000;
    this.cooldownMovimientoMs = opc.cooldownMovimientoMs ?? 120000;
    this.dedupMs = opc.dedupMs ?? 3000;
    this.ventanaSyncMs = opc.ventanaSyncMs ?? 5000;
    this.alEvento = opc.alEvento || (() => {});
    this.alAlerta = opc.alAlerta || (() => {});
    this.alDiagnostico = opc.alDiagnostico || (() => {});
    this.camaras = new Map();
  }

  _cam(camaraId) {
    let c = this.camaras.get(camaraId);
    if (!c) {
      c = {
        conectado: false,
        inicioSyncMs: 0,
        claves: new Map(),
        ultAlerta: { persona: -Infinity, movimiento: -Infinity },
        pendienteMov: null,
        repetidos: 0
      };
      this.camaras.set(camaraId, c);
    }
    return c;
  }

  conectar(camaraId, ahoraMs) {
    const c = this._cam(camaraId);
    c.conectado = true;
    c.inicioSyncMs = ahoraMs;
    c.claves.clear();
    c.pendienteMov = null;
    this.alDiagnostico({ tipo: 'conectado', camaraId });
  }

  desconectar(camaraId) {
    const c = this._cam(camaraId);
    const eraConectado = c.conectado;
    c.conectado = false;
    c.claves.clear();
    c.pendienteMov = null;
    if (eraConectado) this.alDiagnostico({ tipo: 'desconectado', camaraId });
  }

  //descarta formato invalido, sincronizacion inicial y repetidos; solo pasan los cambios reales
  procesar(camaraId, m, ahoraMs) {
    const c = this._cam(camaraId);
    if (!DETECTORES.includes(m.detector) || typeof m.valor !== 'boolean') {
      this.alDiagnostico({ tipo: 'ignorado_formato', camaraId, mensaje: m });
      return;
    }
    if (!c.conectado) {
      this.alDiagnostico({ tipo: 'ignorado_desconectado', camaraId, mensaje: m });
      return;
    }

    const clave = `${m.detector}|${m.fuente || ''}|${m.regla || ''}`;
    const previo = c.claves.get(clave);

    if (previo === undefined) {
      c.claves.set(clave, { valor: m.valor, desde: ahoraMs });
      if (ahoraMs - c.inicioSyncMs <= this.ventanaSyncMs) {
        this.alDiagnostico({ tipo: 'sincronizacion', camaraId, clave, valor: m.valor, operacion: m.operacion });
        return;
      }
      if (!m.valor) {
        this.alDiagnostico({ tipo: 'primer_valor_falso', camaraId, clave });
        return;
      }

    } else if (previo.valor === m.valor) {
      c.repetidos++;
      this.alDiagnostico({ tipo: 'repetido', camaraId, clave, valor: m.valor, operacion: m.operacion });
      return;
    } else {
      c.claves.set(clave, { valor: m.valor, desde: ahoraMs });
    }

    this.alEvento({
      camaraId, detector: m.detector, valor: m.valor,
      transicion: m.valor ? 'subida' : 'bajada',
      topic: m.topic, utc: m.utc, operacion: m.operacion, fuente: m.fuente, regla: m.regla, ahoraMs
    });
    if (m.valor) this._subida(camaraId, c, m, ahoraMs);
  }

  // la persona avisa al instante; el movimiento espera dedupMs por si llega una persona
  _subida(camaraId, c, m, ahoraMs) {
    if (m.detector === 'persona') {
      if (c.pendienteMov) {
        c.pendienteMov = null;
        this.alDiagnostico({ tipo: 'movimiento_absorbido_por_persona', camaraId });
      }
      if (ahoraMs - c.ultAlerta.persona < this.cooldownPersonaMs) {
        this.alDiagnostico({ tipo: 'cooldown', camaraId, detector: 'persona' });
        return;
      }
      c.ultAlerta.persona = ahoraMs;
      this.alAlerta({ camaraId, detector: 'persona', topic: m.topic, utc: m.utc, fuente: m.fuente, regla: m.regla, ahoraMs });
      return;
    }

    if (this._personaPresente(c) || ahoraMs - c.ultAlerta.persona < this.cooldownPersonaMs) {
      this.alDiagnostico({ tipo: 'movimiento_cubierto_por_persona', camaraId });
      return;
    }
    if (c.pendienteMov) {
      this.alDiagnostico({ tipo: 'movimiento_ya_pendiente', camaraId });
      return;
    }
    if (ahoraMs - c.ultAlerta.movimiento < this.cooldownMovimientoMs) {
      this.alDiagnostico({ tipo: 'cooldown', camaraId, detector: 'movimiento' });
      return;
    }

    c.pendienteMov = { dueMs: ahoraMs + this.dedupMs, mensaje: m };
  }

  //Llamar cada segundo: libera los movimientos que esperaban
  tick(ahoraMs) {
    for (const [camaraId, c] of this.camaras) {
      const p = c.pendienteMov;
      if (!p || ahoraMs < p.dueMs) continue;
      c.pendienteMov = null;
      if (!c.conectado) continue;
      if (this._personaPresente(c) || ahoraMs - c.ultAlerta.persona < this.cooldownPersonaMs) {
        this.alDiagnostico({ tipo: 'movimiento_cubierto_por_persona', camaraId });
        continue;
      }
      c.ultAlerta.movimiento = ahoraMs;
      const m = p.mensaje;
      this.alAlerta({ camaraId, detector: 'movimiento', topic: m.topic, utc: m.utc, fuente: m.fuente, regla: m.regla, ahoraMs });
    }
  }

  _personaPresente(c) {
    for (const [k, v] of c.claves) if (k.startsWith('persona|') && v.valor) return true;
    return false;
  }

  estado(camaraId) {
    const c = this.camaras.get(camaraId);
    if (!c || !c.conectado) return { conectado: false, persona: null, movimiento: null };
    const de = (detector) => {
      let hay = false;
      for (const [k, v] of c.claves) {
        if (!k.startsWith(`${detector}|`)) continue;
        hay = true;
        if (v.valor) return true;
      }
      return hay ? false : null;
    };
    return { conectado: true, persona: de('persona'), movimiento: de('movimiento'), repetidos: c.repetidos };
  }
}

module.exports = { MotorEventos };
