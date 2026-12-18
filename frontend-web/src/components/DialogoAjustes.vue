<!-- Engranaje de la pantalla principal: los ajustes de uso diario, fuera de la pagina para no alargarla -->
<script setup>
import Hoja from './Hoja.vue';
import CabeceraHoja from './CabeceraHoja.vue';
import AjustesLista from './AjustesLista.vue';
import { ui } from '../stores/ui.js';
</script>

<template>
  <Hoja v-model="ui.ajustes" titulo="ajustes-titulo">
    <div class="hoja-cuerpo">
      <CabeceraHoja id="ajustes-titulo" titulo="Ajustes" @cerrar="ui.ajustes = false" />
      <AjustesLista />
    </div>
  </Hoja>
</template>
