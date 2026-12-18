<script setup>
import { computed } from 'vue';
import CamaraMini from './CamaraMini.vue';
import { estado, estadoCargado, ocupado, alternarArmado, apagarAlarma } from '../stores/casa.js';
import { vivienda } from '../stores/sesion.js';
import { ui } from '../stores/ui.js';
import { formatearFecha } from '../utils/formato.js';

const alarma = computed(() => !!estado.value.alarma_activa);
const clase = computed(() => {
  if (!vivienda.value) return 'desarmado';
  return alarma.value ? 'alarma' : (estado.value.armado ? 'armado' : 'desarmado');
});

const titular = computed(() => {
  if (!vivienda.value) return 'Aún no tienes una vivienda';
  if (!estadoCargado.value) return 'Consultando la casa';
  if (alarma.value) return estado.value.alarma_motivo || 'Actividad detectada';
  return estado.value.armado ? 'La casa está armada' : 'La casa está desarmada';
});

const subtitular = computed(() => {
  if (!vivienda.value) return 'Crea una o únete con un código de invitación.';
  if (!estadoCargado.value) return '';
  if (alarma.value) return 'La alarma está sonando con la casa armada';
  const e = estado.value;
  return e.actualizado_en
    ? (e.armado ? 'Armada' : 'Desarmada') + ' desde ' + formatearFecha(e.actualizado_en).toLowerCase()
    : '';
});
</script>

<template>
  <section class="escena" :class="clase" aria-label="Estado de la casa">
    <button v-if="vivienda" type="button" class="ajustes-btn" aria-haspopup="dialog" aria-label="Ajustes de la casa" @click="ui.ajustes = true">
      <svg viewBox="0 0 24 24" aria-hidden="true"><path d="M12.22 2h-.44a2 2 0 0 0-2 2v.18a2 2 0 0 1-1 1.73l-.43.25a2 2 0 0 1-2 0l-.15-.08a2 2 0 0 0-2.73.73l-.22.38a2 2 0 0 0 .73 2.73l.15.1a2 2 0 0 1 1 1.72v.51a2 2 0 0 1-1 1.74l-.15.09a2 2 0 0 0-.73 2.73l.22.38a2 2 0 0 0 2.73.73l.15-.08a2 2 0 0 1 2 0l.43.25a2 2 0 0 1 1 1.73V20a2 2 0 0 0 2 2h.44a2 2 0 0 0 2-2v-.18a2 2 0 0 1 1-1.73l.43-.25a2 2 0 0 1 2 0l.15.08a2 2 0 0 0 2.73-.73l.22-.39a2 2 0 0 0-.73-2.73l-.15-.08a2 2 0 0 1-1-1.74v-.5a2 2 0 0 1 1-1.74l.15-.09a2 2 0 0 0 .73-2.73l-.22-.38a2 2 0 0 0-2.73-.73l-.15.08a2 2 0 0 1-2 0l-.43-.25a2 2 0 0 1-1-1.73V4a2 2 0 0 0-2-2z" /><circle cx="12" cy="12" r="3" /></svg>
    </button>
    <div class="texto-escena">
      <h1 class="titular" aria-live="polite"><Transition name="titular" mode="out-in"><span :key="titular">{{ titular }}</span></Transition></h1>
      <p class="subtitular">{{ subtitular }}</p>
    </div>

    <div class="lado">
      <div class="controles">
        <button v-if="alarma" class="boton apagar-alarma" :disabled="ocupado" @click="apagarAlarma">Apagar alarma</button>
        <button
          v-if="vivienda"
          class="boton" :class="estado.armado ? 'desarmar' : 'armar'"
          :disabled="ocupado" @click="alternarArmado"
        >{{ estado.armado ? 'Desarmar la casa' : 'Armar la casa' }}</button>
      </div>
      <CamaraMini />
    </div>
  </section>
</template>
