<!-- Franja bajo el estado de la casa: ultimo evento y acceso al historial completo (que vive en un modal) -->
<script setup>
import { computed } from 'vue';
import { hitos, cargado } from '../stores/casa.js';
import { ui } from '../stores/ui.js';
import { formatearFecha } from '../utils/formato.js';

const ultimo = computed(() => {
  if (!cargado.value) return 'Consultando el servidor';
  const h = hitos.value[0];
  return h ? h.titulo + ' · ' + formatearFecha(h.t) : 'Todavía no hay eventos';
});
const clase = computed(() => (hitos.value[0] ? hitos.value[0].clase : ''));
</script>

<template>
  <button type="button" class="acceso-historial" :class="clase" aria-haspopup="dialog" @click="ui.historial = true">
    <span class="ah-texto">
      <strong>Historial</strong>
      <span class="ah-ultimo">{{ ultimo }}</span>
    </span>
    <span class="ah-ver">
      {{ hitos.length ? 'Ver historial (' + hitos.length + ')' : 'Ver historial' }}
      <svg viewBox="0 0 24 24" aria-hidden="true"><path d="M9 6l6 6-6 6" /></svg>
    </span>
  </button>
</template>
