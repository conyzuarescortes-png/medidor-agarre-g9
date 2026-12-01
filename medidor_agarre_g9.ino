/*
  Medidor de presion de agarre - Grupo 9 (UDD, Electronica Biomedica)
  Firmware v2.7 (Persona 1, 2, 3...; pagina en texto normal) (Parte III)

  PAGINA WEB (http://192.168.4.1):
    1. Persona 1, 2, 3... y mano (el nombre se escribe al final, en el informe).
    2. Medicion inicial: 3 apretones maximos de 3 s con 5 s de descanso -> fuerza maxima de la sesion.
    3. Juego de 60 s con sensibilidad personalizada: el pajaro llega arriba con el 60 % del maximo;
       zona objetivo y LED en el 40 % del maximo.
    4. Informe para el equipo de salud: graficos, maximo de cada apreton y en que momento ocurrio,
       variabilidad (CV), indice de fatiga, tiempo en la zona objetivo, historial y CSV.

  BOTONES DE LA PCB:
    Boton IZQUIERDO (GPIO7) = ENCENDER: pone en cero, empieza a medir y enciende el LED.
    Boton DERECHO   (GPIO6) = APAGAR:   el LED parpadea 3 veces y el ESP32 se duerme (WiFi apagado).
                                        Se despierta con el boton IZQUIERDO y empieza a medir.
  LED (GPIO4): encendido fijo mientras mide. Si AVISO_UMBRAL = true, parpadea rapido
  cuando la presion supera el umbral. Parpadeo continuo sin medir = sensor desconectado.

  Placa:      LILYGO T-OI Plus (ESP32-C3) montada en la PCB del grupo.
  Sensor:     BMP180 dentro de un recipiente sellado, por el cable Grove (SDA=19, SCL=18).
  Biblioteca: Adafruit BMP085 Library (compatible con BMP180).
  Arduino IDE: placa "ESP32C3 Dev Module", USB CDC On Boot: Disabled, 115200 baudios.

  Todo el sistema corre en el microcontrolador: no necesita una aplicacion externa.
  Interfaz: red WiFi "Agarre-G9" (clave 12345678) -> http://192.168.4.1

  RECORRIDO DE UNA MUESTRA (para la defensa):
    1. ADQUISICION   leerSensor()        lee la presion absoluta del BMP180 por I2C.
    2. VALIDACION    validarMuestra()    descarta lecturas imposibles y detecta saturacion.
    3. PROCESAMIENTO procesarMuestra()   resta el cero, actualiza el maximo y detecta repeticiones.
    4. SALIDAS       actualizarLED()     LED de estado y umbral (GPIO4)
                     enviarRegistro()    linea CSV por el puerto serie
                     manejarDatos()      JSON para la pagina web (/datos)
*/
#include <Wire.h>
#include <WiFi.h>
#include <WebServer.h>
#include <Adafruit_BMP085.h>
#include "esp_sleep.h"
#include "driver/gpio.h"

// Pagina web: el texto completo esta AL FINAL del archivo.
extern const char PAGINA[] PROGMEM;
extern const char APP_JS[] PROGMEM;

// ---------- Pines (iguales al esquematico de la PCB) ----------
const int PIN_SDA       = 19;   // conector Grove de la LILYGO (sensor)
const int PIN_SCL       = 18;   // conector Grove de la LILYGO (sensor)
const int PIN_LED       = 4;    // J1-3 -> R3 -> D1 (LED de la PCB)
const int PIN_BTN_APAGAR   = 6;  // J1-5 -> SW1, boton DERECHO (a GND, pull-up interno)
const int PIN_BTN_ENCENDER = 7;  // J1-6 -> SW2, boton IZQUIERDO (a GND, pull-up interno)
const bool AVISO_UMBRAL    = true; // true: el LED parpadea rapido sobre el umbral
const uint8_t BMP180_DIR = 0x77; // direccion I2C del BMP180

// ---------- Parametros de medicion ----------
const unsigned long PERIODO_MS = 100;     // 10 muestras por segundo (requisito: >= 5 Hz)
const long P_MIN_VALIDA   = 30000;        // Pa. Rango del BMP180: 30 a 110 kPa
const long P_MAX_SENSOR   = 110000;       // Pa. Sobre esto el sensor esta saturado
const long P_MAX_VALIDA   = 120000;       // Pa. Sobre esto la lectura se descarta
const long REP_INICIO_PA  = 500;          // una repeticion empieza al superar 0,5 kPa
const long REP_FIN_PA     = 250;          // y termina al bajar de 0,25 kPa (histeresis)
const int  MAX_REPS       = 10;           // se guardan los ultimos 10 maximos
const int  ERRORES_MAX    = 5;            // lecturas invalidas seguidas antes de declarar falla

// ---------- Red ----------
const char* RED   = "Agarre-G9";
const char* CLAVE = "12345678";
void iniciarWiFi();   // se define mas abajo

// ---------- Estado del sistema ----------
enum Estado { DETENIDO, MIDIENDO, ERROR_SENSOR };
Estado estado = ERROR_SENSOR;

Adafruit_BMP085 bmp;
WebServer server(80);

long presionCero = 0;     // referencia tomada con el recipiente en reposo (Pa)
long presion     = 0;     // ultima presion absoluta valida (Pa)
long dif         = 0;     // presion relativa = presion - presionCero (Pa)
long maxSesion   = 0;     // maximo desde la ultima puesta a cero (Pa)
long umbral      = 3000;  // umbral del LED (Pa); se cambia desde la pagina
bool saturado    = false;
int  erroresSeguidos = 0;
unsigned long lecturasInvalidas = 0;

bool enRepeticion = false;
long picoActual   = 0;
long reps[MAX_REPS];
int  nReps        = 0;

unsigned long ultimaMuestra  = 0;
unsigned long ultimoReintento = 0;

// ---------- Antirrebote de pulsadores ----------
struct Boton {
  int pin;
  bool estable;          // HIGH = suelto (pull-up)
  bool ultimoLeido;
  unsigned long tCambio;
};
Boton btnApagar   = {PIN_BTN_APAGAR,   HIGH, HIGH, 0};
Boton btnEncender = {PIN_BTN_ENCENDER, HIGH, HIGH, 0};

// Devuelve true una sola vez por pulsacion (flanco de bajada estable por 50 ms)
bool fuePresionado(Boton &b) {
  bool lectura = digitalRead(b.pin);
  if (lectura != b.ultimoLeido) {
    b.ultimoLeido = lectura;
    b.tCambio = millis();
  }
  if (millis() - b.tCambio > 50 && lectura != b.estable) {
    b.estable = lectura;
    return b.estable == LOW;
  }
  return false;
}

// ============================================================
// 1. ADQUISICION
// ============================================================
bool sensorPresente() {
  Wire.beginTransmission(BMP180_DIR);
  return Wire.endTransmission() == 0;   // 0 = el sensor respondio
}

bool iniciarSensor() {
  if (!sensorPresente()) return false;
  return bmp.begin(BMP085_STANDARD);
}

// Lee la presion absoluta. Devuelve false si el sensor no responde.
bool leerSensor(long &p) {
  if (!sensorPresente()) return false;
  p = bmp.readPressure();               // Pa (compensada en temperatura por la biblioteca)
  return true;
}

// ============================================================
// 2. VALIDACION
// ============================================================
bool validarMuestra(long p) {
  if (p < P_MIN_VALIDA || p > P_MAX_VALIDA) return false;
  saturado = (p > P_MAX_SENSOR);
  return true;
}

// ============================================================
// 3. PROCESAMIENTO
// ============================================================
long promedioPresion(int n) {
  long suma = 0;
  for (int i = 0; i < n; i++) { suma += bmp.readPressure(); delay(10); }
  return suma / n;
}

void ponerEnCero() {
  if (estado == ERROR_SENSOR) return;
  presionCero = promedioPresion(20);    // 20 lecturas con el recipiente en reposo
  dif = 0; maxSesion = 0; nReps = 0; enRepeticion = false; picoActual = 0;
  Serial.printf("# cero: %ld Pa\n", presionCero);
}

void guardarRepeticion(long pico) {
  if (nReps == MAX_REPS) {                // corre la lista y deja espacio al final
    for (int i = 1; i < MAX_REPS; i++) reps[i - 1] = reps[i];
    nReps--;
  }
  reps[nReps++] = pico;
  Serial.printf("# repeticion: %d, maximo: %ld Pa\n", nReps, pico);
}

void procesarMuestra(long p) {
  presion = p;
  dif = presion - presionCero;
  if (dif > maxSesion) maxSesion = dif;

  // Deteccion de repeticiones con histeresis: cada apreton deja su maximo
  if (!enRepeticion && dif > REP_INICIO_PA) { enRepeticion = true; picoActual = dif; }
  if (enRepeticion) {
    if (dif > picoActual) picoActual = dif;
    if (dif < REP_FIN_PA) { enRepeticion = false; guardarRepeticion(picoActual); }
  }
}

// ============================================================
// 4. SALIDAS
// ============================================================
void actualizarLED() {
  if (estado == ERROR_SENSOR) {
    digitalWrite(PIN_LED, (millis() / 100) % 2);      // parpadeo rapido = falla del sensor
  } else if (estado == MIDIENDO) {
    if (AVISO_UMBRAL && dif >= umbral) {
      digitalWrite(PIN_LED, (millis() / 80) % 2);      // parpadeo rapido = se supero el umbral
    } else {
      digitalWrite(PIN_LED, HIGH);                     // encendido fijo = midiendo
    }
  } else {
    digitalWrite(PIN_LED, LOW);
  }
}

void enviarRegistro() {
  // CSV: tiempo_ms, presion_abs_Pa, presion_rel_Pa, maximo_Pa, saturado, repeticiones
  Serial.printf("%lu,%ld,%ld,%ld,%d,%d\n", millis(), presion, dif, maxSesion, saturado, nReps);
}

const char* nombreEstado() {
  switch (estado) {
    case MIDIENDO: return "midiendo";
    case DETENIDO: return "detenido";
    default:       return "error_sensor";
  }
}

void manejarDatos() {
  String j = "{\"estado\":\"" + String(nombreEstado()) + "\"";
  j += ",\"dif\":" + String(dif);
  j += ",\"max\":" + String(maxSesion);
  j += ",\"umbral\":" + String(umbral);
  j += ",\"sat\":" + String(saturado ? "true" : "false");
  j += ",\"invalidas\":" + String(lecturasInvalidas);
  j += ",\"reps\":[";
  for (int i = 0; i < nReps; i++) { if (i) j += ","; j += String(reps[i]); }
  j += "]}";
  server.send(200, "application/json", j);
}

// ---------- Comandos (pulsadores y pagina usan las mismas funciones) ----------
// ENCENDER (boton izquierdo): cero con el recipiente quieto, empieza a medir, LED encendido.
void encender() {
  if (estado == ERROR_SENSOR) { Serial.println("# No se puede encender: el sensor no responde."); return; }
  if (estado == MIDIENDO) return;          // ya estaba encendido
  ponerEnCero();
  estado = MIDIENDO;
  Serial.println("# estado: midiendo");
  Serial.println("t_ms,p_Pa,dif_Pa,max_Pa,saturado,reps");
}

// APAGAR (boton derecho): el LED parpadea 3 veces y el ESP32 se duerme con el WiFi apagado.
// El boton IZQUIERDO lo despierta: vuelve a encender el WiFi y empieza a medir.
void apagar() {
  estado = DETENIDO;
  for (int i = 0; i < 3; i++) {
    digitalWrite(PIN_LED, HIGH); delay(150);
    digitalWrite(PIN_LED, LOW);  delay(150);
  }
  Serial.println("# apagado: boton IZQUIERDO para despertar");
  Serial.flush();
  WiFi.softAPdisconnect(true);
  WiFi.mode(WIFI_OFF);
  while (digitalRead(PIN_BTN_APAGAR) == LOW) delay(10);    // espera a que suelten el boton
  delay(50);
  gpio_wakeup_enable((gpio_num_t)PIN_BTN_ENCENDER, GPIO_INTR_LOW_LEVEL);
  esp_sleep_enable_gpio_wakeup();
  esp_light_sleep_start();                                // aqui queda dormido
  gpio_wakeup_disable((gpio_num_t)PIN_BTN_ENCENDER);      // desperto con el boton izquierdo
  iniciarWiFi();                                          // vuelve a crear la red WiFi
  Serial.println("# despierto");
  encender();
}

// Envia un texto guardado en la memoria flash en trozos de 512 bytes y avisa por el Monitor Serie
void enviarTexto(const char* texto, const char* tipo) {
  unsigned long t = millis();
  size_t largo = strlen_P(texto);
  server.sendHeader("Cache-Control", "no-store");
  server.sendHeader("Connection", "close");
  server.setContentLength(largo);
  server.send(200, tipo, "");
  for (size_t i = 0; i < largo; i += 512) {
    server.sendContent_P(texto + i, (largo - i < 512) ? (largo - i) : 512);
    delay(1);                                   // deja trabajar al WiFi entre trozos
  }
  Serial.printf("# enviado %s (%u bytes) en %lu ms\n", server.uri().c_str(), (unsigned)largo, millis() - t);
}

// Crea la red WiFi con potencia moderada (el ESP32-C3 es mas estable asi)
void iniciarWiFi() {
  WiFi.mode(WIFI_AP);
  WiFi.softAP(RED, CLAVE, 6);                   // canal 6
  WiFi.setTxPower(WIFI_POWER_8_5dBm);
  WiFi.setSleep(false);
}

void configurarServidor() {
  server.on("/", []() { enviarTexto(PAGINA, "text/html"); });
  server.on("/app.js", []() { enviarTexto(APP_JS, "application/javascript"); });
  server.on("/datos", HTTP_GET, []() { server.sendHeader("Cache-Control", "no-store"); server.sendHeader("Connection", "close"); manejarDatos(); });
  server.on("/hola", []() { server.send(200, "text/plain", "hola, el equipo responde"); });
  server.on("/cero", []() { ponerEnCero(); server.send(200, "text/plain", "ok"); });
  server.on("/inicio", []() { encender(); server.send(200, "text/plain", nombreEstado()); });
  server.on("/parar",  []() { server.send(200, "text/plain", "apagando"); delay(100); apagar(); });
  server.on("/umbral", []() {
    float kpa = server.arg("kpa").toFloat();
    if (kpa >= 0.1 && kpa <= 15.0) {       // solo valores dentro del rango util del sensor
      umbral = (long)(kpa * 1000);
      server.send(200, "text/plain", "ok");
    } else {
      server.send(400, "text/plain", "umbral fuera de rango (0,1 a 15 kPa)");
    }
  });
  server.begin();
}

// ============================================================
// INICIO
// ============================================================
void setup() {
  Serial.begin(115200);
  delay(500);
  pinMode(PIN_LED, OUTPUT);
  pinMode(PIN_BTN_APAGAR, INPUT_PULLUP);
  pinMode(PIN_BTN_ENCENDER, INPUT_PULLUP);

  // Autoprueba del LED: dos destellos al encender
  for (int i = 0; i < 2; i++) { digitalWrite(PIN_LED, HIGH); delay(150); digitalWrite(PIN_LED, LOW); delay(150); }

  Wire.begin(PIN_SDA, PIN_SCL);
  if (iniciarSensor()) {
    estado = DETENIDO;
    ponerEnCero();
    Serial.println("# BMP180 OK. Boton IZQUIERDO = encender, DERECHO = apagar.");
  } else {
    estado = ERROR_SENSOR;
    Serial.println("# ERROR: BMP180 no responde. Revisa el cable del sensor (VIN, GND, SCL, SDA).");
  }

  iniciarWiFi();
  Serial.printf("# Red WiFi: %s  ->  http://%s\n", RED, WiFi.softAPIP().toString().c_str());
  configurarServidor();
}

// ============================================================
// CICLO PRINCIPAL
// ============================================================
void loop() {
  server.handleClient();

  if (fuePresionado(btnEncender)) encender();
  if (fuePresionado(btnApagar))   apagar();

  // Si el sensor fallo, reintenta cada 2 s sin bloquear la pagina
  if (estado == ERROR_SENSOR) {
    if (millis() - ultimoReintento > 2000) {
      ultimoReintento = millis();
      if (iniciarSensor()) {
        estado = DETENIDO;
        erroresSeguidos = 0;
        ponerEnCero();
        Serial.println("# BMP180 recuperado. Boton IZQUIERDO = encender.");
      }
    }
  } else if (millis() - ultimaMuestra >= PERIODO_MS) {
    ultimaMuestra = millis();
    long p;
    if (leerSensor(p) && validarMuestra(p)) {
      erroresSeguidos = 0;
      if (estado == MIDIENDO) {
        procesarMuestra(p);
        enviarRegistro();
      }
    } else {
      lecturasInvalidas++;
      if (++erroresSeguidos >= ERRORES_MAX) {
        estado = ERROR_SENSOR;
        Serial.println("# ERROR: se perdio el sensor o llegan datos invalidos.");
      }
    }
  }

  actualizarLED();
}

// ============================================================
// TEXTO DE LA PAGINA WEB (no poner codigo C++ despues de esto)
// ============================================================
// Pagina web servida por el ESP32-C3 (http://192.168.4.1), en dos partes:
//   PAGINA (/)       -> textos, colores y botones
//   APP_JS (/app.js) -> programa: lectura del sensor 10 veces por segundo, juego, graficos e informe
// Cada linea va entre comillas normales ("...\n") y NO como R"rawliteral(...)": el IDE de Arduino
// se confunde con los textos largos tipo raw y metia lineas dentro del programa de la pagina.
// Los graficos se dibujan sin bibliotecas externas (la red no tiene internet).
// Parte 1: HTML y estilos
const char PAGINA[] PROGMEM =
  "<!DOCTYPE html><html lang=\"es\"><head><meta charset=\"utf-8\">\n"
  "<meta name=\"viewport\" content=\"width=device-width,initial-scale=1\">\n"
  "<title>Medidor de agarre G9</title>\n"
  "<style>\n"
  "body{margin:0;padding:10px;background:#fde8f1;color:#4a1d33;font-family:sans-serif}\n"
  ".card{max-width:760px;margin:0 auto 12px;background:#fff;border-radius:16px;padding:14px;box-shadow:0 2px 10px rgba(214,51,132,.12);border:1px solid #f8c8dc}\n"
  "h2,h3{margin:6px 0 10px;color:#c2185b}\n"
  ".oculto{display:none}\n"
  "button{font-size:17px;padding:11px 18px;margin:4px 4px 4px 0;border:0;border-radius:22px;background:#e84f8a;color:#fff}\n"
  "button.sec{background:#f4a6c4;color:#4a1d33}\n"
  "input,select{font-size:17px;padding:8px;border-radius:10px;border:1px solid #f4a6c4;background:#fff7fa;color:#4a1d33;width:100%;box-sizing:border-box;margin:4px 0 10px}\n"
  ".grande{font-size:44px;font-weight:bold;text-align:center;margin:8px 0;color:#c2185b}\n"
  ".instr{font-size:26px;font-weight:bold;text-align:center;min-height:34px}\n"
  ".fuerte{color:#d81b60}.suelta{color:#8e5bb5}\n"
  ".estado{font-size:14px;color:#9c5a78}\n"
  "canvas{width:100%;background:#fffafc;border-radius:10px;display:block;margin:6px 0}\n"
  "table{width:100%;border-collapse:collapse;font-size:15px}\n"
  "td,th{padding:6px;border-bottom:1px solid #f8d3e3;text-align:left}\n"
  ".aviso{color:#d84315;font-weight:bold}\n"
  ".nota{font-size:13px;color:#9c5a78}\n"
  "@media print{body{background:#fff;color:#000}.card{box-shadow:none}button{display:none}}\n"
  "</style></head><body>\n"
  "\n"
  "<div class=\"card\"><h2>Medidor de agarre &ndash; Grupo 9</h2>\n"
  "<div class=\"estado\" id=\"estado\">Conectando con el equipo...</div></div>\n"
  "\n"
  "<!-- 1. DATOS DE LA PERSONA -->\n"
  "<div class=\"card\" id=\"pRegistro\"><h3>1. Nueva medici&oacute;n: <span id=\"etiqueta\">Persona 1</span></h3>\n"
  "<p class=\"nota\">El nombre se puede escribir al final, en el informe.</p>\n"
  "<label>Mano evaluada</label><select id=\"mano\"><option>Derecha</option><option>Izquierda</option></select>\n"
  "<p class=\"nota\">Postura sugerida: sentado, codo a 90&deg;, antebrazo neutro. Suelte el recipiente antes de continuar.</p>\n"
  "<button onclick=\"iniciarCalibracion()\">Comenzar medici&oacute;n</button>\n"
  "<div id=\"historial\"></div></div>\n"
  "\n"
  "<!-- 2. CALIBRACION -->\n"
  "<div class=\"card oculto\" id=\"pCalib\"><h3>2. Medici&oacute;n inicial: 3 apretones m&aacute;ximos</h3>\n"
  "<p class=\"nota\">Apriete lo m&aacute;s fuerte que pueda mientras diga APRIETA y suelte cuando diga SUELTA.</p>\n"
  "<div class=\"instr\" id=\"cInstr\">Prep&aacute;rese...</div>\n"
  "<div class=\"grande\"><span id=\"cValor\">0.00</span> kPa</div>\n"
  "<canvas id=\"cGraf\" width=\"720\" height=\"260\"></canvas>\n"
  "<div id=\"cResultado\"></div>\n"
  "<div id=\"cBotones\" class=\"oculto\">\n"
  "<button onclick=\"iniciarJuego()\">Comenzar juego</button>\n"
  "<button class=\"sec\" onclick=\"iniciarCalibracion()\">Repetir medici&oacute;n</button></div></div>\n"
  "\n"
  "<!-- 3. JUEGO -->\n"
  "<div class=\"card oculto\" id=\"pJuego\"><h3>3. Juego</h3>\n"
  "<div class=\"instr\"><span id=\"jTiempo\">60</span> s &nbsp;|&nbsp; Puntaje: <span id=\"jPuntaje\">0</span></div>\n"
  "<canvas id=\"jCanvas\" width=\"700\" height=\"360\" style=\"background:#87ceeb\"></canvas>\n"
  "<p class=\"nota\">Apriete para subir, suelte para bajar. Arriba = <span id=\"jEscala\">--</span> kPa (calculado para esta persona).</p>\n"
  "<button class=\"sec\" onclick=\"terminarJuego()\">Terminar ahora</button></div>\n"
  "\n"
  "<!-- 4. INFORME -->\n"
  "<div class=\"card oculto\" id=\"pInforme\"><h3>4. Informe para el equipo de salud</h3>\n"
  "<div id=\"iEncabezado\"></div>\n"
  "<h3>Medici&oacute;n inicial (3 apretones m&aacute;ximos)</h3>\n"
  "<canvas id=\"iCalib\" width=\"720\" height=\"240\"></canvas>\n"
  "<div id=\"iTablaCalib\"></div>\n"
  "<h3>Durante el juego</h3>\n"
  "<canvas id=\"iJuego\" width=\"720\" height=\"260\"></canvas>\n"
  "<canvas id=\"iPicos\" width=\"720\" height=\"220\"></canvas>\n"
  "<div id=\"iTablaJuego\"></div>\n"
  "<h3>Interpretaci&oacute;n</h3>\n"
  "<div id=\"iInterp\"></div>\n"
  "<p class=\"nota\">Prototipo educativo de banco, sin validaci&oacute;n cl&iacute;nica. Mide presi&oacute;n relativa (kPa) dentro de un recipiente sellado; los valores dependen del inflado y del recipiente, por lo que solo deben compararse entre sesiones con el mismo montaje. No reemplaza a un dinam&oacute;metro calibrado ni la evaluaci&oacute;n profesional.</p>\n"
  "<button onclick=\"descargarCSV()\">Descargar datos (CSV)</button>\n"
  "<button class=\"sec\" onclick=\"window.print()\">Imprimir / guardar PDF</button>\n"
  "<button class=\"sec\" onclick=\"nuevaPersona()\">Nueva persona</button></div>\n"
  "\n"
  "<script>\n"
  "// Cargador: baja el programa /app.js y, si no llega, lo vuelve a pedir (hasta 5 veces)\n"
  "window.onerror = function(m, u, l){ document.getElementById('estado').textContent = 'Error en la pagina: ' + m + ' (linea ' + l + ')'; };\n"
  "var intentosApp = 0;\n"
  "function cargarApp(){\n"
  "  intentosApp++;\n"
  "  var n = intentosApp, sc = document.createElement('script');\n"
  "  sc.src = '/app.js?n=' + n + '&t=' + Date.now();\n"
  "  sc.onerror = function(){ if (n == intentosApp) reintentarApp(); };\n"
  "  document.body.appendChild(sc);\n"
  "  setTimeout(function(){ if (!window.appCargada && n == intentosApp) reintentarApp(); }, 6000);\n"
  "}\n"
  "function reintentarApp(){\n"
  "  if (window.appCargada) return;\n"
  "  if (intentosApp < 5) { document.getElementById('estado').textContent = 'Cargando el programa... intento ' + (intentosApp + 1) + ' de 5'; cargarApp(); }\n"
  "  else document.getElementById('estado').textContent = 'El programa no termino de cargar. Acerque el iPad al equipo y recargue la pagina.';\n"
  "}\n"
  "document.getElementById('estado').textContent = 'Cargando el programa...';\n"
  "cargarApp();\n"
  "</script></body></html>\n";

// Parte 2: programa (JavaScript)
const char APP_JS[] PROGMEM =
  "// Programa de la pagina (se descarga aparte desde /app.js)\n"
  "window.appCargada = true;\n"
  "document.getElementById('estado').textContent = 'Pagina cargada. Buscando el equipo...';\n"
  "// ---------------- Parametros (se acortan con ?rapido=1 para probar) ----------------\n"
  "var RAPIDO = location.search.indexOf('rapido') >= 0;\n"
  "var CAL_APRETON = RAPIDO ? 1500 : 3000;   // ms apretando en cada intento\n"
  "var CAL_DESCANSO = RAPIDO ? 1500 : 5000;  // ms de descanso entre intentos\n"
  "var CAL_PREP = RAPIDO ? 1000 : 3000;      // cuenta regresiva inicial\n"
  "var DUR_JUEGO = RAPIDO ? 12000 : 60000;   // duracion del juego\n"
  "var FRAC_ESCALA = 0.6;   // el pajaro llega arriba con el 60 % de la fuerza maxima (esfuerzo submaximo)\n"
  "var FRAC_OBJETIVO = 0.4; // zona objetivo / LED: 40 % de la fuerza maxima\n"
  "var REP_INI = 0.5, REP_FIN = 0.25; // kPa: deteccion de apretones (igual que el firmware)\n"
  "\n"
  "// ---------------- Estado ----------------\n"
  "var kpa = 0, est = '', fase = 'registro', t0 = 0;\n"
  "var persona = {}, calib = [], juego = [], resCal = null, resJuego = null;\n"
  "var marcasCal = []; // [ini, fin] de cada ventana de apriete\n"
  "\n"
  "function $(id){ return document.getElementById(id); }\n"
  "function ver(id){ ['pRegistro','pCalib','pJuego','pInforme'].forEach(function(p){ $(p).classList.toggle('oculto', p != id); }); }\n"
  "function ahora(){ return (performance.now() - t0) / 1000; }\n"
  "function f2(x){ return (Math.round(x * 100) / 100).toFixed(2); }\n"
  "function f1(x){ return (Math.round(x * 10) / 10).toFixed(1); }\n"
  "\n"
  "// ---------------- Lectura del equipo (10 veces por segundo) ----------------\n"
  "// Se usa XMLHttpRequest con tiempo limite: funciona en todos los Safari/iPad y nunca queda esperando para siempre.\n"
  "var fallos = 0;\n"
  "function pedir(url, listo){\n"
  "  var x = new XMLHttpRequest(), hecho = false;\n"
  "  function fin(ok){ if (hecho) return; hecho = true; if (listo) listo(ok, x.responseText); }\n"
  "  x.open('GET', url + (url.indexOf('?') < 0 ? '?' : '&') + 't=' + Date.now(), true);\n"
  "  x.timeout = 2500;\n"
  "  x.onload = function(){ fin(x.status == 200); };\n"
  "  x.onerror = function(){ fin(false); };\n"
  "  x.ontimeout = function(){ fin(false); };\n"
  "  x.send();\n"
  "}\n"
  "function leer(){\n"
  "  pedir('/datos', function(ok, txt){\n"
  "    var d = null;\n"
  "    if (ok) { try { d = JSON.parse(txt); } catch (e) { d = null; } }\n"
  "    if (!d) { fallos++; $('estado').textContent = 'Sin conexion con el equipo (red Agarre-G9). Reintento ' + fallos + '...'; setTimeout(leer, 500); return; }\n"
  "    fallos = 0;\n"
  "    est = d.estado; kpa = d.dif / 1000;\n"
  "    var t2 = 'Equipo: ' + est.replace('_', ' ');\n"
  "    if (d.sat) t2 += ' | FUERA DE RANGO: apriete menos';\n"
  "    if (est == 'error_sensor') t2 += ' | revise el cable del sensor';\n"
  "    $('estado').textContent = t2;\n"
  "    var t = ahora();\n"
  "    if (fase == 'calib') { calib.push([t, kpa]); $('cValor').textContent = f2(kpa); graficar($('cGraf'), [{datos: calib, color: '#e84f8a'}], {ventanas: marcasCal}); }\n"
  "    if (fase == 'juego') juego.push([t, kpa]);\n"
  "    setTimeout(leer, 100);\n"
  "  });\n"
  "}\n"
  "if (!window.leyendo) { window.leyendo = true; leer(); }\n"
  "\n"
  "// ---------------- 2. Calibracion: 3 apretones maximos ----------------\n"
  "function iniciarCalibracion(){\n"
  "  var et = 'Persona ' + (leerHistorial().length + 1);\n"
  "  persona = { etiqueta: et, nombre: et, mano: $('mano').value, fecha: new Date() };\n"
  "  calib = []; marcasCal = []; resCal = null;\n"
  "  $('cResultado').innerHTML = ''; $('cBotones').classList.add('oculto');\n"
  "  ver('pCalib');\n"
  "  pedir('/inicio', function(){ pedir('/cero', function(){\n"
  "    t0 = performance.now(); fase = 'calib';\n"
  "    var pasos = [['Prepárese: suelte el recipiente', '', CAL_PREP]];\n"
  "    for (var i = 1; i <= 3; i++) {\n"
  "      pasos.push(['APRIETA FUERTE (' + i + '/3)', 'fuerte', CAL_APRETON]);\n"
  "      pasos.push([i < 3 ? 'SUELTA y descansa' : 'SUELTA', 'suelta', i < 3 ? CAL_DESCANSO : 1500]);\n"
  "    }\n"
  "    correrPasos(pasos, 0, terminarCalibracion);\n"
  "  }); });\n"
  "}\n"
  "function correrPasos(pasos, i, fin){\n"
  "  if (i >= pasos.length) return fin();\n"
  "  var p = pasos[i];\n"
  "  $('cInstr').textContent = p[0]; $('cInstr').className = 'instr ' + p[1];\n"
  "  if (p[1] == 'fuerte') marcasCal.push([ahora(), ahora() + p[2] / 1000]);\n"
  "  setTimeout(function(){ correrPasos(pasos, i + 1, fin); }, p[2]);\n"
  "}\n"
  "function terminarCalibracion(){\n"
  "  fase = 'listo';\n"
  "  // Maximo dentro de cada ventana de apriete (+1 s de margen para respuestas lentas)\n"
  "  var intentos = marcasCal.map(function(m){\n"
  "    var pico = 0, tPico = m[0], tInicio = null;\n"
  "    calib.forEach(function(s){\n"
  "      if (s[0] >= m[0] && s[0] <= m[1] + 1) {\n"
  "        if (tInicio === null && s[1] > REP_INI) tInicio = s[0];\n"
  "        if (s[1] > pico) { pico = s[1]; tPico = s[0]; }\n"
  "      }\n"
  "    });\n"
  "    return { pico: pico, tPico: tPico, tSubida: tInicio === null ? null : tPico - tInicio };\n"
  "  });\n"
  "  var picos = intentos.map(function(x){ return x.pico; });\n"
  "  var max = Math.max.apply(null, picos), prom = media(picos), cv = prom > 0 ? 100 * desv(picos) / prom : 0;\n"
  "  resCal = { intentos: intentos, max: max, prom: prom, cv: cv };\n"
  "  graficar($('cGraf'), [{datos: calib, color: '#e84f8a'}], {ventanas: marcasCal, puntos: intentos.map(function(x){ return [x.tPico, x.pico]; })});\n"
  "  var html = tablaCalib();\n"
  "  if (max < 1) html += '<p class=\"aviso\">La presión máxima fue muy baja (&lt; 1 kPa). Revise el sellado del recipiente y repita.</p>';\n"
  "  else if (cv > 15) html += '<p class=\"aviso\">Los 3 intentos variaron mucho (CV &gt; 15 %). Se recomienda repetir la medición.</p>';\n"
  "  html += '<p>Sensibilidad del juego ajustada: arriba con <b>' + f2(FRAC_ESCALA * max) + ' kPa</b> (60 % del máximo). Zona objetivo y LED: <b>' + f2(FRAC_OBJETIVO * max) + ' kPa</b> (40 %).</p>';\n"
  "  $('cResultado').innerHTML = html;\n"
  "  $('cBotones').classList.toggle('oculto', false);\n"
  "  $('cInstr').textContent = 'Medición terminada'; $('cInstr').className = 'instr';\n"
  "}\n"
  "function tablaCalib(){\n"
  "  var h = '<table><tr><th>Intento</th><th>Máximo (kPa)</th><th>Tiempo hasta el máximo (s)</th></tr>';\n"
  "  resCal.intentos.forEach(function(x, i){ h += '<tr><td>' + (i + 1) + '</td><td>' + f2(x.pico) + '</td><td>' + (x.tSubida === null ? '-' : f1(x.tSubida)) + '</td></tr>'; });\n"
  "  h += '<tr><td><b>Máximo</b></td><td><b>' + f2(resCal.max) + '</b></td><td></td></tr>';\n"
  "  h += '<tr><td>Promedio · CV</td><td>' + f2(resCal.prom) + ' · ' + f1(resCal.cv) + ' %</td><td></td></tr></table>';\n"
  "  return h;\n"
  "}\n"
  "\n"
  "// ---------------- 3. Juego con sensibilidad personalizada ----------------\n"
  "var c, g, W, H, escala, objetivo, birdY, cols, puntaje, tFin, cuadros = 0, animando = false;\n"
  "var BX = 140, R = 16, HUECO = 140, VEL = 2.5, ANCHO = 60;\n"
  "function iniciarJuego(){\n"
  "  escala = Math.max(0.5, FRAC_ESCALA * resCal.max);\n"
  "  objetivo = FRAC_OBJETIVO * resCal.max;\n"
  "  pedir('/umbral?kpa=' + Math.min(15, Math.max(0.1, objetivo)).toFixed(2));\n"
  "  $('jEscala').textContent = f2(escala);\n"
  "  c = $('jCanvas'); g = c.getContext('2d'); W = c.width; H = c.height;\n"
  "  birdY = H - 40; cols = []; puntaje = 0; juego = []; cuadros = 0;\n"
  "  ver('pJuego');\n"
  "  pedir('/cero', function(){\n"
  "    t0 = performance.now(); fase = 'juego'; tFin = performance.now() + DUR_JUEGO;\n"
  "    if (!animando) { animando = true; requestAnimationFrame(cuadro); }\n"
  "  });\n"
  "}\n"
  "function cuadro(){\n"
  "  if (fase != 'juego') { animando = false; return; }\n"
  "  var resta = Math.max(0, (tFin - performance.now()) / 1000);\n"
  "  $('jTiempo').textContent = Math.ceil(resta);\n"
  "  var f = Math.max(0, Math.min(kpa / escala, 1));\n"
  "  birdY += ((H - SUELO - R - 6) - f * (H - SUELO - 2 * R - 16) - birdY) * 0.2;\n"
  "  cuadros++;\n"
  "  if (cuadros % 110 == 0) cols.push({ x: W, y: 40 + Math.random() * (H - SUELO - 80 - HUECO), ok: false });\n"
  "  cols.forEach(function(o){ o.x -= VEL; });\n"
  "  cols = cols.filter(function(o){ return o.x > -ANCHO; });\n"
  "  cols.forEach(function(o){\n"
  "    if (!o.ok && o.x + ANCHO < BX - R) { o.ok = true;\n"
  "      if (birdY - R > o.y && birdY + R < o.y + HUECO) puntaje++; }\n"
  "  });\n"
  "  $('jPuntaje').textContent = puntaje;\n"
  "  dibujarFondo();\n"
  "  var yObj = (H - SUELO - R - 6) - Math.min(objetivo / escala, 1) * (H - SUELO - 2 * R - 16);\n"
  "  g.strokeStyle = 'rgba(255,255,255,0.8)'; g.lineWidth = 2; g.setLineDash([8, 6]); g.beginPath(); g.moveTo(0, yObj); g.lineTo(W, yObj); g.stroke(); g.setLineDash([]); g.lineWidth = 1;\n"
  "  cols.forEach(function(o){ dibujarTubo(o.x, 0, o.y, true); dibujarTubo(o.x, o.y + HUECO, H - SUELO - o.y - HUECO, false); });\n"
  "  dibujarSuelo();\n"
  "  dibujarPajaro(BX, birdY, f);\n"
  "  if (resta <= 0) return terminarJuego();\n"
  "  requestAnimationFrame(cuadro);\n"
  "}\n"
  "// Dibujo del juego (cielo, nubes, tubos, suelo y pajaro)\n"
  "var SUELO = 34, desplaz = 0;\n"
  "var nubes = [{x: 80, y: 60, s: 1}, {x: 330, y: 40, s: 0.7}, {x: 560, y: 90, s: 1.2}];\n"
  "function dibujarFondo(){\n"
  "  var cielo = g.createLinearGradient(0, 0, 0, H);\n"
  "  cielo.addColorStop(0, '#5fb3e8'); cielo.addColorStop(0.7, '#a9dcf5'); cielo.addColorStop(1, '#d9f1fb');\n"
  "  g.fillStyle = cielo; g.fillRect(0, 0, W, H);\n"
  "  g.fillStyle = '#9cc9a0'; g.beginPath(); g.moveTo(0, H - SUELO);\n"
  "  for (var i = 0; i <= W; i += 20) g.lineTo(i, H - SUELO - 30 - 18 * Math.sin((i + desplaz * 0.3) / 70));\n"
  "  g.lineTo(W, H - SUELO); g.fill();\n"
  "  nubes.forEach(function(n){\n"
  "    n.x -= 0.3 * n.s; if (n.x < -90) n.x = W + 60;\n"
  "    g.fillStyle = 'rgba(255,255,255,0.92)'; g.beginPath();\n"
  "    g.arc(n.x, n.y, 18 * n.s, 0, 2 * Math.PI); g.arc(n.x + 22 * n.s, n.y - 9 * n.s, 22 * n.s, 0, 2 * Math.PI);\n"
  "    g.arc(n.x + 46 * n.s, n.y, 17 * n.s, 0, 2 * Math.PI); g.fill();\n"
  "  });\n"
  "}\n"
  "function dibujarTubo(x, y, alto, arriba){\n"
  "  if (alto <= 0) return;\n"
  "  var gr = g.createLinearGradient(x, 0, x + ANCHO, 0);\n"
  "  gr.addColorStop(0, '#4c9a2a'); gr.addColorStop(0.4, '#8ed64f'); gr.addColorStop(1, '#3d7f22');\n"
  "  g.fillStyle = gr; g.fillRect(x, y, ANCHO, alto);\n"
  "  g.strokeStyle = '#2e5e17'; g.lineWidth = 2; g.strokeRect(x, y, ANCHO, alto);\n"
  "  var by = arriba ? y + alto - 18 : y;\n"
  "  g.fillStyle = gr; g.fillRect(x - 5, by, ANCHO + 10, 18); g.strokeRect(x - 5, by, ANCHO + 10, 18); g.lineWidth = 1;\n"
  "}\n"
  "function dibujarSuelo(){\n"
  "  desplaz += VEL;\n"
  "  g.fillStyle = '#ded895'; g.fillRect(0, H - SUELO, W, SUELO);\n"
  "  g.fillStyle = '#73bf2e'; g.fillRect(0, H - SUELO, W, 8);\n"
  "  g.fillStyle = '#c9c27a';\n"
  "  for (var i = -(desplaz % 24); i < W; i += 24) g.fillRect(i, H - SUELO + 14, 12, 4);\n"
  "}\n"
  "function dibujarPajaro(x, y, f){\n"
  "  g.save(); g.translate(x, y); g.rotate((0.5 - f) * 0.6);\n"
  "  g.fillStyle = '#f7c531'; g.beginPath(); g.ellipse(0, 0, R + 2, R - 2, 0, 0, 2 * Math.PI); g.fill();\n"
  "  g.strokeStyle = '#8a6a00'; g.lineWidth = 1.5; g.stroke();\n"
  "  g.fillStyle = '#fbe9a0'; g.beginPath(); g.ellipse(2, 6, 9, 5, 0, 0, 2 * Math.PI); g.fill();\n"
  "  var ala = Math.sin(performance.now() / 70) * 5;\n"
  "  g.fillStyle = '#f0a81c'; g.beginPath(); g.ellipse(-7, 1 + ala * 0.4, 9, 5 + ala * 0.3, -0.3, 0, 2 * Math.PI); g.fill(); g.stroke();\n"
  "  g.fillStyle = '#fff'; g.beginPath(); g.arc(8, -6, 6, 0, 2 * Math.PI); g.fill(); g.stroke();\n"
  "  g.fillStyle = '#000'; g.beginPath(); g.arc(10, -6, 2.6, 0, 2 * Math.PI); g.fill();\n"
  "  g.fillStyle = '#f2662e'; g.beginPath(); g.moveTo(R - 1, -2); g.lineTo(R + 11, 2); g.lineTo(R - 1, 6); g.closePath(); g.fill(); g.stroke();\n"
  "  g.restore(); g.lineWidth = 1;\n"
  "}\n"
  "function terminarJuego(){\n"
  "  if (fase != 'juego') return;\n"
  "  fase = 'listo';\n"
  "  resJuego = analizarJuego();\n"
  "  guardarHistorial();\n"
  "  mostrarInforme();\n"
  "}\n"
  "\n"
  "// ---------------- Analisis ----------------\n"
  "function media(a){ return a.length ? a.reduce(function(s, x){ return s + x; }, 0) / a.length : 0; }\n"
  "function desv(a){ if (a.length < 2) return 0; var m = media(a); return Math.sqrt(a.reduce(function(s, x){ return s + (x - m) * (x - m); }, 0) / (a.length - 1)); }\n"
  "function analizarJuego(){\n"
  "  var reps = [], dentro = false, pico = 0, tPico = 0, tIni = 0, sobre = 0, dt = 0.1;\n"
  "  juego.forEach(function(s, i){\n"
  "    var v = s[1];\n"
  "    if (i > 0) dt = s[0] - juego[i - 1][0];\n"
  "    if (v >= objetivo) sobre += dt;\n"
  "    if (!dentro && v > REP_INI) { dentro = true; pico = v; tPico = s[0]; tIni = s[0]; }\n"
  "    if (dentro) { if (v > pico) { pico = v; tPico = s[0]; }\n"
  "      if (v < REP_FIN) { dentro = false; reps.push({ pico: pico, t: tPico, dur: s[0] - tIni }); } }\n"
  "  });\n"
  "  if (dentro) reps.push({ pico: pico, t: tPico, dur: juego[juego.length - 1][0] - tIni });\n"
  "  var dur = juego.length ? juego[juego.length - 1][0] : 0;\n"
  "  var picos = reps.map(function(r){ return r.pico; });\n"
  "  var maxR = reps.reduce(function(m, r){ return r.pico > m.pico ? r : m; }, { pico: 0, t: 0 });\n"
  "  var n = Math.min(3, Math.floor(picos.length / 2)), fatiga = null;\n"
  "  if (n >= 1) { var a = media(picos.slice(0, n)), b = media(picos.slice(-n)); fatiga = a > 0 ? 100 * (a - b) / a : null; }\n"
  "  return { reps: reps, dur: dur, maxR: maxR, prom: media(picos), pctMax: resCal.max > 0 ? 100 * media(picos) / resCal.max : 0,\n"
  "           pctSobre: dur > 0 ? 100 * sobre / dur : 0, fatiga: fatiga, n: n, frec: dur > 0 ? 60 * reps.length / dur : 0 };\n"
  "}\n"
  "\n"
  "// ---------------- 4. Informe ----------------\n"
  "function mostrarInforme(){\n"
  "  ver('pInforme');\n"
  "  var p = persona, j = resJuego;\n"
  "  $('iEncabezado').innerHTML = '<table><tr><td>Persona</td><td><b>' + esc(p.etiqueta) + '</b></td></tr><tr><td>Nombre (opcional)</td><td><input id=\"iNombre\" placeholder=\"Escriba el nombre aqu&iacute;\" oninput=\"cambiarNombre(this.value)\"></td></tr><tr><td>Mano</td><td>' + p.mano +\n"
  "    '</td></tr><tr><td>Fecha</td><td>' + p.fecha.toLocaleString('es-CL') + '</td></tr><tr><td>Fuerza máxima (referencia de la sesión)</td><td><b>' + f2(resCal.max) + ' kPa</b></td></tr></table>';\n"
  "  graficar($('iCalib'), [{datos: calib, color: '#e84f8a'}], {ventanas: marcasCal, puntos: resCal.intentos.map(function(x){ return [x.tPico, x.pico]; }), titulo: 'Presión durante la medición inicial (kPa)'});\n"
  "  $('iTablaCalib').innerHTML = tablaCalib();\n"
  "  graficar($('iJuego'), [{datos: juego, color: '#e84f8a'}], {lineas: [[objetivo, '#7b3fa8', 'objetivo 40 %'], [resCal.max, '#c62828', 'máximo inicial']],\n"
  "    puntos: j.reps.map(function(r){ return [r.t, r.pico]; }), destacar: [j.maxR.t, j.maxR.pico], titulo: 'Presión durante el juego (kPa)'});\n"
  "  barras($('iPicos'), j.reps.map(function(r){ return r.pico; }), objetivo, 'Máximo de cada apretón durante el juego (kPa)');\n"
  "  var h = '<table><tr><th>Indicador</th><th>Valor</th></tr>';\n"
  "  h += '<tr><td>Duración</td><td>' + f1(j.dur) + ' s</td></tr>';\n"
  "  h += '<tr><td>Apretones detectados</td><td>' + j.reps.length + ' (' + f1(j.frec) + ' por minuto)</td></tr>';\n"
  "  h += '<tr><td>Mayor apretón</td><td>' + f2(j.maxR.pico) + ' kPa, a los ' + f1(j.maxR.t) + ' s</td></tr>';\n"
  "  h += '<tr><td>Promedio de los máximos</td><td>' + f2(j.prom) + ' kPa (' + f1(j.pctMax) + ' % de la fuerza máxima inicial)</td></tr>';\n"
  "  h += '<tr><td>Tiempo sobre la zona objetivo (40 %)</td><td>' + f1(j.pctSobre) + ' % del juego</td></tr>';\n"
  "  h += '<tr><td>Índice de fatiga (primeros vs últimos ' + j.n + ' apretones)</td><td>' + (j.fatiga === null ? 'insuficientes apretones' : f1(j.fatiga) + ' %') + '</td></tr>';\n"
  "  h += '<tr><td>Puntaje del juego</td><td>' + puntaje + '</td></tr></table>';\n"
  "  $('iTablaJuego').innerHTML = h;\n"
  "  $('iInterp').innerHTML = interpretar();\n"
  "}\n"
  "function interpretar(){\n"
  "  var j = resJuego, l = [];\n"
  "  if (resCal.cv <= 10) l.push('Los 3 apretones máximos fueron <b>consistentes</b> (CV ' + f1(resCal.cv) + ' %).');\n"
  "  else if (resCal.cv <= 15) l.push('Variabilidad <b>moderada</b> entre los apretones máximos (CV ' + f1(resCal.cv) + ' %).');\n"
  "  else l.push('Variabilidad <b>alta</b> entre los apretones máximos (CV ' + f1(resCal.cv) + ' %): puede deberse a dolor, técnica, distracción o esfuerzo no máximo. Conviene repetir la medición.');\n"
  "  if (j.fatiga !== null) {\n"
  "    if (j.fatiga <= 10) l.push('La fuerza se mantuvo <b>estable</b> durante el juego (índice de fatiga ' + f1(j.fatiga) + ' %).');\n"
  "    else if (j.fatiga <= 25) l.push('Disminución <b>moderada</b> de la fuerza hacia el final (índice de fatiga ' + f1(j.fatiga) + ' %).');\n"
  "    else l.push('Disminución <b>marcada</b> de la fuerza hacia el final (índice de fatiga ' + f1(j.fatiga) + ' %): considerar pausas o sesiones más cortas.');\n"
  "  }\n"
  "  if (j.pctSobre < 20) l.push('Pasó poco tiempo en la zona objetivo (' + f1(j.pctSobre) + ' %): la exigencia podría ser alta para esta persona.');\n"
  "  else if (j.pctSobre > 70) l.push('Pasó la mayor parte del tiempo sobre la zona objetivo (' + f1(j.pctSobre) + ' %): la exigencia podría aumentarse.');\n"
  "  if (j.maxR.pico > resCal.max * 1.1) l.push('Durante el juego superó su máximo inicial: la medición inicial pudo subestimar su fuerza.');\n"
  "  l.push('Comparar estos valores con sesiones anteriores de la misma persona y con el mismo recipiente.');\n"
  "  var hist = leerHistorial().filter(function(x){ return x.nombre.toLowerCase() == persona.nombre.toLowerCase() && x.mano == persona.mano; });\n"
  "  if (hist.length > 1) { var prev = hist[hist.length - 2];\n"
  "    var cambio = prev.max > 0 ? 100 * (resCal.max - prev.max) / prev.max : 0;\n"
  "    l.push('Respecto de la sesión anterior (' + new Date(prev.fecha).toLocaleDateString('es-CL') + '), la fuerza máxima cambió ' + (cambio >= 0 ? '+' : '') + f1(cambio) + ' %.'); }\n"
  "  return '<ul><li>' + l.join('</li><li>') + '</li></ul>';\n"
  "}\n"
  "function esc(s){ return s.replace(/[&<>\"]/g, function(ch){ return {'&':'&amp;','<':'&lt;','>':'&gt;','\"':'&quot;'}[ch]; }); }\n"
  "\n"
  "// ---------------- Graficos (sin bibliotecas externas: la red no tiene internet) ----------------\n"
  "function graficar(cv, series, op){\n"
  "  var x = cv.getContext('2d'), w = cv.width, h = cv.height, ml = 48, mr = 12, mt = op.titulo ? 26 : 10, mb = 30;\n"
  "  x.clearRect(0, 0, w, h); x.fillStyle = '#fffafc'; x.fillRect(0, 0, w, h);\n"
  "  var tmax = 1, vmax = 1;\n"
  "  series.forEach(function(s){ s.datos.forEach(function(p){ if (p[0] > tmax) tmax = p[0]; if (p[1] > vmax) vmax = p[1]; }); });\n"
  "  (op.lineas || []).forEach(function(l){ if (l[0] > vmax) vmax = l[0]; });\n"
  "  vmax *= 1.15;\n"
  "  function X(t){ return ml + (w - ml - mr) * t / tmax; }\n"
  "  function Y(v){ return h - mb - (h - mt - mb) * Math.max(0, v) / vmax; }\n"
  "  x.font = '12px sans-serif'; x.fillStyle = '#8a5a72'; x.strokeStyle = '#f6dbe7'; x.lineWidth = 1;\n"
  "  for (var i = 0; i <= 4; i++) { var v = vmax * i / 4; x.beginPath(); x.moveTo(ml, Y(v)); x.lineTo(w - mr, Y(v)); x.stroke(); x.fillText(f1(v), 6, Y(v) + 4); }\n"
  "  var paso = tmax > 40 ? 10 : (tmax > 15 ? 5 : 2);\n"
  "  for (var t = 0; t <= tmax; t += paso) x.fillText(t + ' s', X(t) - 8, h - 10);\n"
  "  if (op.titulo) { x.font = 'bold 14px sans-serif'; x.fillStyle = '#7a1f4b'; x.fillText(op.titulo, ml, 17); x.font = '12px sans-serif'; }\n"
  "  (op.ventanas || []).forEach(function(m){ x.fillStyle = 'rgba(232,79,138,0.14)'; x.fillRect(X(m[0]), mt, X(m[1]) - X(m[0]), h - mt - mb); });\n"
  "  (op.lineas || []).forEach(function(l){ x.strokeStyle = l[1]; x.setLineDash([6, 5]); x.beginPath(); x.moveTo(ml, Y(l[0])); x.lineTo(w - mr, Y(l[0])); x.stroke(); x.setLineDash([]);\n"
  "    x.fillStyle = l[1]; x.fillText(l[2], w - mr - x.measureText(l[2]).width, Y(l[0]) - 4); });\n"
  "  series.forEach(function(s){ x.strokeStyle = s.color; x.lineWidth = 2; x.beginPath();\n"
  "    s.datos.forEach(function(p, k){ if (k) x.lineTo(X(p[0]), Y(p[1])); else x.moveTo(X(p[0]), Y(p[1])); }); x.stroke(); x.lineWidth = 1; });\n"
  "  (op.puntos || []).forEach(function(p){ x.fillStyle = '#c62828'; x.beginPath(); x.arc(X(p[0]), Y(p[1]), 4, 0, 2 * Math.PI); x.fill(); });\n"
  "  if (op.destacar && op.destacar[1] > 0) { var d = op.destacar; x.strokeStyle = '#c62828'; x.lineWidth = 2; x.beginPath(); x.arc(X(d[0]), Y(d[1]), 9, 0, 2 * Math.PI); x.stroke(); x.lineWidth = 1;\n"
  "    x.fillStyle = '#c62828'; var et = 'mayor: ' + f2(d[1]) + ' kPa a los ' + f1(d[0]) + ' s'; x.fillText(et, Math.min(X(d[0]) + 12, w - mr - x.measureText(et).width), Math.max(Y(d[1]) - 10, mt + 12)); }\n"
  "}\n"
  "function barras(cv, vals, ref, titulo){\n"
  "  var x = cv.getContext('2d'), w = cv.width, h = cv.height, ml = 48, mr = 12, mt = 26, mb = 26;\n"
  "  x.clearRect(0, 0, w, h); x.fillStyle = '#fffafc'; x.fillRect(0, 0, w, h);\n"
  "  x.font = 'bold 14px sans-serif'; x.fillStyle = '#7a1f4b'; x.fillText(titulo, ml, 17); x.font = '12px sans-serif';\n"
  "  if (!vals.length) { x.fillStyle = '#8a5a72'; x.fillText('No se detectaron apretones.', ml, h / 2); return; }\n"
  "  var vmax = Math.max(ref, Math.max.apply(null, vals)) * 1.15, bw = (w - ml - mr) / vals.length;\n"
  "  function Y(v){ return h - mb - (h - mt - mb) * v / vmax; }\n"
  "  vals.forEach(function(v, i){ x.fillStyle = v >= ref ? '#e84f8a' : '#f6b8d1'; x.fillRect(ml + i * bw + bw * 0.15, Y(v), bw * 0.7, h - mb - Y(v));\n"
  "    x.fillStyle = '#8a5a72'; if (vals.length <= 30) x.fillText(String(i + 1), ml + i * bw + bw * 0.4, h - 8); });\n"
  "  x.strokeStyle = '#7b3fa8'; x.setLineDash([6, 5]); x.beginPath(); x.moveTo(ml, Y(ref)); x.lineTo(w - mr, Y(ref)); x.stroke(); x.setLineDash([]);\n"
  "  x.fillStyle = '#7b3fa8'; x.fillText('objetivo', w - mr - 50, Y(ref) - 4);\n"
  "  x.fillStyle = '#8a5a72'; x.fillText(f1(vmax / 1.15), 6, Y(vmax / 1.15) + 4); x.fillText('0', 6, h - mb);\n"
  "}\n"
  "\n"
  "// ---------------- Historial en este navegador y CSV ----------------\n"
  "function leerHistorial(){ try { return JSON.parse(localStorage.getItem('agarreG9') || '[]'); } catch (e) { return []; } }\n"
  "function guardarHistorial(){\n"
  "  var h = leerHistorial();\n"
  "  h.push({ nombre: persona.nombre, mano: persona.mano, fecha: persona.fecha.toISOString(), max: resCal.max, cv: resCal.cv,\n"
  "           prom: resJuego.prom, fatiga: resJuego.fatiga, sobre: resJuego.pctSobre, reps: resJuego.reps.length });\n"
  "  try { localStorage.setItem('agarreG9', JSON.stringify(h.slice(-200))); } catch (e) {}\n"
  "  mostrarHistorial();\n"
  "}\n"
  "function mostrarHistorial(){\n"
  "  var h = leerHistorial();\n"
  "  if (!h.length) { $('historial').innerHTML = ''; return; }\n"
  "  var s = '<h3>Sesiones anteriores en este dispositivo</h3><table><tr><th>Fecha</th><th>Nombre</th><th>Mano</th><th>Máx (kPa)</th><th>Fatiga</th></tr>';\n"
  "  h.slice(-8).reverse().forEach(function(x){ s += '<tr><td>' + new Date(x.fecha).toLocaleDateString('es-CL') + '</td><td>' + esc(x.nombre) + '</td><td>' + x.mano + '</td><td>' + f2(x.max) + '</td><td>' + (x.fatiga === null ? '-' : f1(x.fatiga) + ' %') + '</td></tr>'; });\n"
  "  $('historial').innerHTML = s + '</table>';\n"
  "}\n"
  "mostrarHistorial();\n"
  "function descargarCSV(){\n"
  "  var l = ['nombre;' + persona.nombre, 'mano;' + persona.mano, 'fecha;' + persona.fecha.toISOString(), 'max_kPa;' + f2(resCal.max), 'cv_pct;' + f1(resCal.cv), '', 'fase;t_s;presion_kPa'];\n"
  "  calib.forEach(function(s){ l.push('medicion;' + s[0].toFixed(2) + ';' + s[1].toFixed(3)); });\n"
  "  juego.forEach(function(s){ l.push('juego;' + s[0].toFixed(2) + ';' + s[1].toFixed(3)); });\n"
  "  var a = document.createElement('a');\n"
  "  a.href = URL.createObjectURL(new Blob([l.join('\\n')], { type: 'text/csv' }));\n"
  "  a.download = 'agarre_' + persona.nombre.replace(/\\s+/g, '_') + '_' + persona.fecha.toISOString().slice(0, 10) + '.csv';\n"
  "  a.click();\n"
  "}\n"
  "// El nombre se escribe al final (en el informe); si queda vacio se usa 'Persona N'\n"
  "function cambiarNombre(v){\n"
  "  persona.nombre = v.trim() || persona.etiqueta;\n"
  "  var h = leerHistorial();\n"
  "  if (h.length) { h[h.length - 1].nombre = persona.nombre; try { localStorage.setItem('agarreG9', JSON.stringify(h)); } catch (e) {} }\n"
  "  mostrarHistorial();\n"
  "}\n"
  "function mostrarEtiqueta(){ $('etiqueta').textContent = 'Persona ' + (leerHistorial().length + 1); }\n"
  "mostrarEtiqueta();\n"
  "function nuevaPersona(){ fase = 'registro'; mostrarEtiqueta(); ver('pRegistro'); }\n"
  "\n";
