<!-- Linea de tiempo completa en un modal: la pantalla principal solo muestra el ultimo evento -->
<script setup>
import Hoja from './Hoja.vue';
import CabeceraHoja from './CabeceraHoja.vue';
import { hitos, cargado } from '../stores/casa.js';
import { ui } from '../stores/ui.js';
import { formatearFecha } from '../utils/formato.js';
</script>

<template>
  <Hoja v-model="ui.historial" class="ancha" titulo="historial-titulo">
    <div class="hoja-cuerpo">
      <CabeceraHoja id="historial-titulo" titulo="Historial" :nota="hitos.length ? hitos.length + ' eventos' : ''" @cerrar="ui.historial = false" />
      <ol class="linea">
        <li v-if="!cargado" class="cargando">Consultando el servidor</li>
        <li v-else-if="!hitos.length" class="vacio">Todavía no hay eventos. Abre una puerta o pasa frente a un sensor para generar el primero.</li>
        <template v-else>
          <li v-for="(h, i) in hitos" :key="h.t + h.titulo + i" class="hito" :class="h.clase">
            <div class="riel"><span class="marca"></span></div>
            <div class="texto">
              <div class="quien">{{ h.titulo }}</div>
              <div class="cuando">{{ formatearFecha(h.t) }}{{ h.detalle }}</div>
            </div>
          </li>
        </template>
      </ol>
    </div>
  </Hoja>
</template>
