-- Migracion 003: reenvios seguros y alarmas ocurridas sin conexion.
--   uid_evento -> identificador unico que el concentrador le pone a cada evento (arranque + contador). Si la
--                 cola reenvia un evento porque no recibio la confirmacion, el servidor lo reconoce y no lo duplica.
--   disparo    -> el concentrador marca los eventos que hicieron sonar la alarma; si llegan mucho despues de
--                 ocurrir, el servidor avisa "alarma ocurrida sin conexion" (la sirena ya sono localmente).

ALTER TABLE mediciones ADD COLUMN IF NOT EXISTS uid_evento TEXT;
ALTER TABLE mediciones ADD COLUMN IF NOT EXISTS disparo BOOLEAN NOT NULL DEFAULT FALSE;

CREATE UNIQUE INDEX IF NOT EXISTS mediciones_uid_unico
    ON mediciones (vivienda_id, uid_evento) WHERE uid_evento IS NOT NULL;
