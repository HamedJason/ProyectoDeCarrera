<!-- Cabecera comun de los modales grandes: titulo y boton de cerrar -->
<script setup>
defineProps({ id: { type: String, required: true }, titulo: { type: String, required: true }, nota: { type: String, default: '' } });
defineEmits(['cerrar']);
</script>

<template>
  <header class="hoja-cab">
    <div class="hoja-cab-texto">
      <h3 :id="id">{{ titulo }}</h3>
      <p v-if="nota" class="nota">{{ nota }}</p>
    </div>
    <button type="button" class="panel-cerrar" aria-label="Cerrar" @click="$emit('cerrar')">
      <svg viewBox="0 0 24 24" aria-hidden="true"><path d="M6 6l12 12M18 6L6 18" /></svg>
    </button>
  </header>
</template>
