-- Migracion 002: cuando OCURRIO un evento vs. cuando LLEGO al servidor.
-- Hasta ahora la hora de cada medicion era la de su llegada (creado_en). Con la cola offline del concentrador, un
-- evento puede llegar horas despues de ocurrir; el historial y el "ultimo estado" deben usar la hora real.
--   creado_en     -> cuando llego al servidor (no cambia; se conserva como "recibido")
--   ocurrido_en   -> cuando ocurrio (la informa el concentrador; si no, es igual a la llegada)
--   origen_tiempo -> de donde sale esa hora: dispositivo (reloj NTP del concentrador), reconstruido (calculada
--                    con el tiempo transcurrido desde el arranque cuando se recupero la hora) o servidor.

ALTER TABLE mediciones ADD COLUMN IF NOT EXISTS ocurrido_en TIMESTAMPTZ;
ALTER TABLE mediciones ADD COLUMN IF NOT EXISTS origen_tiempo TEXT NOT NULL DEFAULT 'servidor';

-- Las filas anteriores no tienen mejor dato que su llegada.
UPDATE mediciones SET ocurrido_en = creado_en WHERE ocurrido_en IS NULL;

ALTER TABLE mediciones ALTER COLUMN ocurrido_en SET DEFAULT NOW();
ALTER TABLE mediciones ALTER COLUMN ocurrido_en SET NOT NULL;

ALTER TABLE mediciones DROP CONSTRAINT IF EXISTS mediciones_origen_tiempo_chk;
ALTER TABLE mediciones ADD CONSTRAINT mediciones_origen_tiempo_chk
    CHECK (origen_tiempo IN ('dispositivo', 'reconstruido', 'servidor'));

CREATE INDEX IF NOT EXISTS idx_mediciones_vivienda_ocurrido
    ON mediciones (vivienda_id, ocurrido_en DESC);
CREATE INDEX IF NOT EXISTS idx_mediciones_sensor_ocurrido
    ON mediciones (vivienda_id, sensor_id, ocurrido_en DESC);
