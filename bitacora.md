# Bitácora — Grupo 9

| Fecha | Evento / problema | Acción o corrección |
|---|---|---|
| 10-09-2026 | Entrega 1: propuesta con celda de carga + HX711 (0–300 N). | Ver `docs/informes/Avance_1_propuesta_y_requerimientos.pdf`. |
| 02-10-2026 | Se decide probar un sensor de presión BMP180 dentro de un guante sellado. | Prueba en banco con LILYGO T-OI Plus por el conector Grove. |
| 02-10-2026 | El cable Grove tenía los colores en otro orden (amarillo = GND). | Hilos identificados por posición en el conector y verificados con multímetro. |
| 02-10-2026 | Error de compilación: faltaba la biblioteca del sensor. | Instalada *Adafruit BMP085 Library* (compatible con BMP180). |
| 02-10-2026 | Lectura correcta: ruido en reposo del orden de ±15 Pa; la presión sube al comprimir el guante. | Se desarrolla la página web y el juego controlado por presión. |
| 20-10-2026 | Esquemático y PCB Rev 1–2 en KiCad. J1 y J2 quedaron contiguos al pasar a la placa. | Zócalos fijados a 22,86 mm (formato D1 mini). |
| 20-10-2026 | DRC: 56 diferencias de paridad con el esquemático. | Huellas reenlazadas por referencia: paridad 0. |
| 30-10-2026 | Revisión docente: pistas por la cara inferior a 0,8 mm. | Rev 3: ruteo completo en B.Cu, DRC 0 errores, Gerbers generados. |
| 30-10-2026 | La guía exige además separación de 0,8 mm, 4 agujeros de 3,2 mm y versión/equipo en serigrafía. | Rev 4: placa de 70 × 70 mm, H1–H4, huella del LED adaptada (pads 1,7 mm), C2 con paso 2,5 mm, bibliotecas con rutas relativas. |
| 13-11-2026 | Se recibe una placa fresada que no corresponde al diseño del grupo (filas de 16 pines). | Se compara con la vista de cobre de la Rev 4 y se descarta. |
| 20-11-2026 | Montaje de la placa fabricada (Rev 3). Los componentes se insertaron primero por el lado del cobre. | Se retiran y se montan por el lado sin cobre; soldadura en el lado del cobre. C2 y D1 con el pad cuadrado como referencia de polaridad. |
| 20-11-2026 | Orientación de la LILYGO: riesgo de invertir las filas (3V3 en 5V). | Prueba en seco antes de soldar los pines; RST y TX sobre los pads cuadrados de J1 y J2. |
| 26-11-2026 | Firmware v1.0: pulsadores, LED de umbral, estados, manejo de fallas del sensor, máximo por repetición y registro CSV. | Compilado para ESP32-C3 (arduino-esp32 3.0.7) sin errores ni avisos. |
| 26-11-2026 | Llega la PCB Rev 4 fabricada en China. | Zócalos J1 y J2 soldados por la cara inferior; LILYGO debajo de la placa. Prueba de LED y botones correcta. La Rev 3 CNC (filas invertidas) se descarta. |
| 27-11-2026 | Firmware v2.0: medición inicial de 3 apretones, juego con sensibilidad por persona (60 % / 40 % del máximo), informe para salud con CV, índice de fatiga e historial. | Compilado sin errores; probado con señal simulada en el navegador. |
| 27-11-2026 | La página quedaba en «Conectando con el equipo…» en iPad y computador. | Se agregan mensajes de error en la página; el error mostró que el IDE de Arduino insertaba líneas `#line` dentro del texto de la página. v2.7: página como texto normal al final del `.ino`, en dos partes con reintentos. Funciona. |
| 27-11-2026 | Se simplifica el inicio: Persona 1, 2, 3…; el nombre se escribe en el informe. | v2.7. |
| 28-11-2026 | Diseño de la carcasa redonda en PLA con salida de 16 mm para el cable del sensor. | STL en `electronica/outputs/carcasa_3d/`. |
| 28-11-2026 | El profesor autoriza usar resultados simulados para las pruebas de la defensa. | Datos en `docs/resultados_simulados/`, marcados como simulados. Etiqueta `v2.0-defensa`. |
