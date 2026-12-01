// =====================================================================
//  INNOVA CARTY - SMART CART (ESP32 DevKitC) - CODIGO v5.5 (Wi-Fi + backend + menu)
//  Todo lo del v4 + conexion con el backend (Render + Supabase):
//   - Envia los productos leidos, el peso y los eventos (bloqueo, ayuda, pago)
//   - Recibe el pago hecho desde la app (Yape / Plin / tarjeta) y el
//     desbloqueo hecho desde la Web Console o la app de administrador
//   - Menu en la pantalla con el joystick: vincular app (QR), pagar (QR),
//     quitar producto, pedir ayuda y saldo de la tarjeta
//   - QR para vincular: INNOVACARTY|CART-0427|LINK
//   - QR para pagar:    INNOVACARTY|CART-0427|PAY|total (la app abre el pago)
//   - Balanza HX711 opcional (USAR_BALANZA)
//
//  Placa: ESP32 Dev Module  |  Partition Scheme: Huge APP (3MB No OTA)
//  Librerias: MFRC522, Adafruit SSD1306, Adafruit GFX,
//             HX711 Arduino Library (Bogdan Necula),
//             NimBLE-Arduino (h2zero) version 2.x
//  v5.3: el BLE usa NimBLE (mucho mas liviano) para que quede RAM para el HTTPS
//  v5.4: guarda el carrito en memoria flash (sobrevive a un reinicio) y dice
//        por que se reinicio la placa (bajo voltaje, error, etc.)
//  v5.5: carrito montado. Pantalla OLED a 100 kHz (cables largos) y joystick
//        calibrado al encender (centro medido + filtro) para que el menu no
//        se mueva solo. Comando "calibrar" por el monitor serie.
//        Con USAR_EJES_JOYSTICK = false el menu se maneja solo con el click:
//        click = siguiente opcion, mantener 1 s = elegir.
//        El lector RFID se revisa cada 5 s y se reinicia solo si su antena se apago.
// =====================================================================
#include <SPI.h>
#include <Wire.h>
#include <MFRC522.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>
#include <NimBLEDevice.h>
#include <Preferences.h>
#include <qrcode.h>
#include <WiFi.h>
#include <WiFiMulti.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include "HX711.h"
#include "esp_bt.h"
#include "esp_heap_caps.h"
#include "esp_system.h"

// ------------------------- CONFIGURACION (EDITA AQUI) -------------------------
// Dos redes de 2.4 GHz: se conecta a la que este disponible (la de mejor senal)
const char* WIFI1_SSID = "Sandra";
const char* WIFI1_PASS = "aNtiucuchos567";
const char* WIFI2_SSID = "Galaxy S26 FE 7D29";
const char* WIFI2_PASS = "123456789";
const char* API_BASE   = "https://innova-carty-backend.onrender.com/api/v1/devices/carts/";
const char* CART_ID    = "CART-0427";
const char* DEVICE_KEY = "innova-cart-0427-lab";   // igual que DEVICE_API_KEY en Render

const bool  USAR_BALANZA       = false;            // true cuando la celda este soldada
const float FACTOR_CALIBRACION = 420.0;            // el que te dio el sketch de calibracion
const bool  USAR_EJES_JOYSTICK = false;            // false: menu solo con el click (ejes con falsos movimientos)

// ------------------------------- PINES -------------------------------
const int RFID_SS = 5, RFID_RST = 21;
const int OLED_SDA = 26, OLED_SCL = 27;
const int LED_1 = 25, LED_2 = 17, LED_3 = 22;      // OK, aviso, bloqueo
const int BUZZER = 32;
const int BOTON = 13, JOY_SW = 14, JOY_VRX = 34, JOY_VRY = 35;
const int SERVO_PIN = 33;
const int HX_DT = 16, HX_SCK = 4;

// ----------------------------- TARJETAS -----------------------------
const char* TARJETA_PAGO       = "DB4D1554";       // tarjeta blanca = pago en el carrito
const char* LLAVERO_SUPERVISOR = "73D07E8E";       // llavero azul = supervisor

// ----------------------------- REGLAS -----------------------------
const float SALDO_INICIAL = 50.00;
const char* PREFIJO_PUERTA = "INNOVA-SALIDA";
const int UMBRAL_ZONA_SALIDA = -50;                // mas fuerte que -50 = en la puerta
const int UMBRAL_LEJOS = -75;                      // mas debil que -75 = ya salio
const unsigned long VIGENCIA_PAGO_MS = 15UL * 60UL * 1000UL;
const unsigned long PULSACION_LARGA_MS = 3000;
const unsigned long PULSACION_MEDIA_MS = 1000;      // mantener 1 s = elegir en el menu
const unsigned long GRACIA_SUPERVISOR_MS = 30000;
const unsigned long CONSULTA_API_MS = 2000;
const int ANGULO_LIBRE = 0, ANGULO_BLOQUEO = 90;

// ----------------------------- CATALOGO -----------------------------
struct Producto { const char* uid; const char* nombre; float precio; int pesoGramos; int cantidad; };
Producto catalogo[] = {
  {"04414793C92A81", "Leche",     4.80, 1030, 0},
  {"04464793C92A81", "Arroz",     5.90, 1000, 0},
  {"044D4593C92A81", "Galletas",  2.50,  150, 0},
  {"04534593C92A81", "Yogurt",    6.50, 1050, 0},
  {"04654293C92A81", "Atun",      6.20,  170, 0},
  {"04CA2AAE752681", "Pan",       8.50,  600, 0},
  {"04962BAE752681", "Gaseosa",   3.00,  530, 0},
  {"04952BAE752681", "Azucar",    4.20, 1000, 0},
  {"04F12EAE752681", "Fideos",    3.80,  500, 0},
  {"04EF2EAE752681", "Chocolate", 4.50,  100, 0},
};
const int N_PRODUCTOS = sizeof(catalogo) / sizeof(catalogo[0]);

// ------------------------------ TIPOS ------------------------------
struct EventoRed { char tipo[20]; char detalle[48]; char zona[24]; uint8_t intentos; };
struct Boton { int pin; unsigned long desde; bool largoHecho; bool antes; bool medioHecho; };

// ----------------------------- OBJETOS -----------------------------
Adafruit_SSD1306 oled(128, 64, &Wire, -1, 100000, 100000);   // 100 kHz: cables largos
MFRC522 rfid(RFID_SS, RFID_RST);
Preferences prefs;
HX711 balanza;
NimBLEScan* scanner;
WiFiMulti wifiMulti;

enum Estado { EN_SESION, ESPERANDO_PAGO, PAGADO, BLOQUEADO };
Estado estado = EN_SESION;

float saldo = SALDO_INICIAL;
float presupuesto = 0;                 // lo pone el comprador desde la app
bool modoRetirar = false;
String ultimoProducto = "";
String aviso = "";
unsigned long avisoHasta = 0;
unsigned long graciaHasta = 0;
unsigned long pagadoEn = 0;
bool paseUsado = false;
String medioPago = "";
// Pantallas del menu (el estado de la compra va aparte)
enum Pantalla { P_PRINCIPAL, P_MENU, P_QR_VINCULAR, P_SALDO };
Pantalla pantalla = P_PRINCIPAL;
const char* OPCIONES[] = {"Ver mi compra", "Vincular app (QR)", "Pagar (QR)", "Quitar producto", "Pedir ayuda", "Saldo tarjeta"};
const int N_OPCIONES = sizeof(OPCIONES) / sizeof(OPCIONES[0]);
int opcion = 0;
unsigned long ultimaInteraccion = 0;
String ultimoUid = "";
unsigned long ultimoUidEn = 0;

// Balanza
bool balanzaOk = false;
int pesoEstable = -1, pesoEnviado = -1;
float lecturaAnterior = 0;
unsigned long estableDesde = 0, ultimaLecturaPeso = 0;

// ------------------------- PUERTA (BLE, nucleo 0) -------------------------
volatile int rssiPromedio = -100;
char puertaCercana[24] = "";
portMUX_TYPE muxPuerta = portMUX_INITIALIZER_UNLOCKED;

class CallbackEscaneo : public NimBLEScanCallbacks {
 public:
  volatile int rssi = -100;
  char puerta[24] = "";
  void onResult(const NimBLEAdvertisedDevice* d) override {
    if (!d->haveName()) return;
    std::string nombre = d->getName();
    if (nombre.rfind(PREFIJO_PUERTA, 0) == 0 && d->getRSSI() > rssi) {
      rssi = d->getRSSI();
      strncpy(puerta, nombre.c_str(), sizeof(puerta) - 1);
    }
  }
};
CallbackEscaneo callbackEscaneo;

void tareaPuerta(void*) {
  int historial[3] = {-100, -100, -100};
  int i = 0;
  for (;;) {
    callbackEscaneo.rssi = -100;
    callbackEscaneo.puerta[0] = '\0';
    scanner->getResults(1000, false);   // escanea 1 s (no guarda resultados, solo el callback)
    historial[i] = callbackEscaneo.rssi;
    i = (i + 1) % 3;
    int promedio = (historial[0] + historial[1] + historial[2]) / 3;
    portENTER_CRITICAL(&muxPuerta);
    rssiPromedio = promedio;
    if (callbackEscaneo.puerta[0]) strncpy(puertaCercana, callbackEscaneo.puerta, sizeof(puertaCercana) - 1);
    portEXIT_CRITICAL(&muxPuerta);
    vTaskDelay(pdMS_TO_TICKS(100));
  }
}

// --------------------------- RED (nucleo 0) ---------------------------
QueueHandle_t colaEventos;
SemaphoreHandle_t mutexRed;
char bufEstado[700];
volatile bool estadoPendiente = false;
unsigned long estadoProgramadoEn = 0;    // envio diferido hasta que el peso se estabilice

// Lo ultimo que dijo el servidor (protegido por mutexRed)
char estadoServidor[16] = "";
float presupuestoServidor = -1;
uint32_t respuestasServidor = 0;
volatile bool wifiOk = false, apiOk = false;

// Reacciones a lo que dice el servidor
bool servidorVioBloqueo = false;   // el servidor ya registro nuestro bloqueo
bool esperandoCierre = false;      // mandamos EXIT y esperamos que deje de decir PAID
bool pesoNoCoincide = false;       // el servidor marco DISCREPANCY

String valorJson(const String& json, const char* clave) {
  String patron = String("\"") + clave + "\":";
  int i = json.indexOf(patron);
  if (i < 0) return "";
  i += patron.length();
  if (json[i] == '"') {
    int fin = json.indexOf('"', i + 1);
    return fin < 0 ? "" : json.substring(i + 1, fin);
  }
  int fin = i;
  while (fin < (int)json.length() && json[fin] != ',' && json[fin] != '}') fin++;
  return json.substring(i, fin);
}

void procesarRespuesta(const String& json) {
  String est = valorJson(json, "status");
  String pre = valorJson(json, "budget");
  if (est.length() == 0) return;
  xSemaphoreTake(mutexRed, portMAX_DELAY);
  strncpy(estadoServidor, est.c_str(), sizeof(estadoServidor) - 1);
  presupuestoServidor = pre.length() ? pre.toFloat() : -1;
  respuestasServidor++;
  xSemaphoreGive(mutexRed);
}

bool llamarApi(WiFiClientSecure& cliente, const char* metodo, const char* ruta, const String& cuerpo) {
  HTTPClient http;
  String url = String(API_BASE) + CART_ID + ruta;
  if (!http.begin(cliente, url)) return false;
  http.setConnectTimeout(15000);
  http.setTimeout(20000);
  http.addHeader("X-Device-Key", DEVICE_KEY);
  http.addHeader("Content-Type", "application/json");
  int codigo;
  if (strcmp(metodo, "GET") == 0) codigo = http.GET();
  else if (strcmp(metodo, "PUT") == 0) codigo = http.PUT(cuerpo);
  else codigo = http.POST(cuerpo);
  String respuesta = codigo > 0 ? http.getString() : "";
  http.end();

  if (codigo >= 200 && codigo < 300) {
    apiOk = true;
    procesarRespuesta(respuesta);
    return true;
  }
  if (codigo == 401) {
    apiOk = false;
    Serial.println("[API] 401: DEVICE_KEY no coincide con DEVICE_API_KEY de Render");
    return true;                      // no tiene sentido reintentar
  }
  if (codigo >= 400 && codigo < 500) { // el servidor rechazo la accion (ej. pago con peso raro)
    apiOk = true;
    Serial.printf("[API] %s %s rechazado (%d): %s\n", metodo, ruta, codigo, valorJson(respuesta, "message").c_str());
    return true;
  }
  apiOk = false;
  char errorTls[100] = "";
  cliente.lastError(errorTls, sizeof(errorTls));
  Serial.printf("[API] %s %s -> error %d (%s) | TLS: %s | RAM libre: %u | bloque max: %u\n",
                metodo, ruta, codigo, HTTPClient::errorToString(codigo).c_str(), errorTls,
                (unsigned)ESP.getFreeHeap(), (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
  return false;
}

void tareaRed(void*) {
  WiFiClientSecure cliente;
  cliente.setInsecure();             // prototipo de laboratorio: no valida el certificado
  unsigned long ultimaConsulta = 0;
  bool bootEnviado = false;

  for (;;) {
    if (WiFi.status() != WL_CONNECTED) {
      wifiOk = false;
      apiOk = false;
      wifiMulti.run(10000);          // prueba las redes guardadas
      if (WiFi.status() != WL_CONNECTED) {
        vTaskDelay(pdMS_TO_TICKS(2000));
        continue;
      }
    }
    if (!wifiOk) {
      wifiOk = true;
      Serial.print("[WiFi] Conectado a ");
      Serial.print(WiFi.SSID());
      Serial.print(" | IP: ");
      Serial.println(WiFi.localIP());
    }

    if (!bootEnviado) {
      bootEnviado = llamarApi(cliente, "POST", "/events", "{\"type\":\"BOOT\",\"detail\":\"Firmware v5.5\"}");
      if (!bootEnviado) { vTaskDelay(pdMS_TO_TICKS(3000)); continue; }
      estadoPendiente = true;
    }

    EventoRed ev;
    if (xQueueReceive(colaEventos, &ev, 0) == pdTRUE) {
      String cuerpo = String("{\"type\":\"") + ev.tipo + "\",\"detail\":\"" + ev.detalle + "\",\"zone\":\"" + ev.zona + "\"}";
      if (!llamarApi(cliente, "POST", "/events", cuerpo) && ++ev.intentos < 4) {
        xQueueSendToFront(colaEventos, &ev, 0);
        vTaskDelay(pdMS_TO_TICKS(2000));
      }
      continue;
    }

    if (estadoPendiente) {
      char copia[sizeof(bufEstado)];
      xSemaphoreTake(mutexRed, portMAX_DELAY);
      strncpy(copia, bufEstado, sizeof(copia));
      estadoPendiente = false;
      xSemaphoreGive(mutexRed);
      if (!llamarApi(cliente, "PUT", "/state", String(copia))) {
        estadoPendiente = true;
        vTaskDelay(pdMS_TO_TICKS(2000));
      }
      continue;
    }

    if (millis() - ultimaConsulta > CONSULTA_API_MS) {
      ultimaConsulta = millis();
      llamarApi(cliente, "GET", "", "");
    }
    vTaskDelay(pdMS_TO_TICKS(50));
  }
}

void enviarEvento(const char* tipo, const String& detalle, const String& zona) {
  EventoRed ev = {};
  strncpy(ev.tipo, tipo, sizeof(ev.tipo) - 1);
  strncpy(ev.detalle, detalle.c_str(), sizeof(ev.detalle) - 1);
  strncpy(ev.zona, zona.c_str(), sizeof(ev.zona) - 1);
  if (xQueueSend(colaEventos, &ev, 0) != pdTRUE) Serial.println("[API] Cola de eventos llena");
}

void enviarEstadoAhora() {
  String s = "{\"items\":[";
  bool primero = true;
  for (int i = 0; i < N_PRODUCTOS; i++) {
    if (catalogo[i].cantidad <= 0) continue;
    if (!primero) s += ",";
    s += "{\"tag\":\"";
    s += catalogo[i].uid;
    s += "\",\"quantity\":";
    s += catalogo[i].cantidad;
    s += "}";
    primero = false;
  }
  s += "],\"measuredWeight\":";
  s += balanzaOk ? pesoEnviado : -1;
  s += "}";
  xSemaphoreTake(mutexRed, portMAX_DELAY);
  strncpy(bufEstado, s.c_str(), sizeof(bufEstado) - 1);
  estadoPendiente = true;
  xSemaphoreGive(mutexRed);
  estadoProgramadoEn = 0;
}

// Con balanza espera 2.5 s a que el peso se estabilice; sin balanza envia ya.
void programarEstado() {
  if (balanzaOk) estadoProgramadoEn = millis() + 2500;
  else enviarEstadoAhora();
}

// ----------------------------- AYUDAS -----------------------------
float totalCarrito() {
  float t = 0;
  for (int i = 0; i < N_PRODUCTOS; i++) t += catalogo[i].precio * catalogo[i].cantidad;
  return t;
}

int cantidadCarrito() {
  int n = 0;
  for (int i = 0; i < N_PRODUCTOS; i++) n += catalogo[i].cantidad;
  return n;
}

void bip(int ms) {
  digitalWrite(BUZZER, HIGH);
  delay(ms);
  digitalWrite(BUZZER, LOW);
}

void bips(int veces, int ms) {
  for (int i = 0; i < veces; i++) {
    bip(ms);
    delay(80);
  }
}

void moverServo(int angulo) {
  int us = map(angulo, 0, 180, 500, 2400);
  ledcWrite(SERVO_PIN, (uint32_t)us * 65535 / 20000);
}

void avisoBreve(const String& texto, unsigned long ms) {
  aviso = texto;
  avisoHasta = millis() + ms;
}

void guardarSaldo() { prefs.putFloat("saldo", saldo); }

// El carrito se guarda en la flash: si la placa se reinicia, no se pierde la compra
void guardarCarrito() {
  uint8_t c[N_PRODUCTOS];
  for (int i = 0; i < N_PRODUCTOS; i++) c[i] = (uint8_t)constrain(catalogo[i].cantidad, 0, 255);
  prefs.putBytes("carrito", c, sizeof(c));
}

void vaciarCarritoGuardado() {
  uint8_t c[N_PRODUCTOS] = {0};
  prefs.putBytes("carrito", c, sizeof(c));
}

bool recuperarCarrito() {
  uint8_t c[N_PRODUCTOS];
  if (!prefs.isKey("carrito") || prefs.getBytesLength("carrito") != sizeof(c)) return false;
  prefs.getBytes("carrito", c, sizeof(c));
  bool hay = false;
  for (int i = 0; i < N_PRODUCTOS; i++) {
    catalogo[i].cantidad = c[i];
    if (c[i]) hay = true;
  }
  return hay;
}

const char* motivoReinicio() {
  switch (esp_reset_reason()) {
    case ESP_RST_POWERON:  return "se conecto la energia";
    case ESP_RST_EXT:      return "boton EN";
    case ESP_RST_SW:       return "reinicio por software";
    case ESP_RST_BROWNOUT: return "BAJO VOLTAJE (brownout): revisa servo y cables";
    case ESP_RST_PANIC:    return "ERROR del programa (panic)";
    case ESP_RST_INT_WDT:
    case ESP_RST_TASK_WDT:
    case ESP_RST_WDT:      return "WATCHDOG: el programa se colgo";
    default:               return "otro";
  }
}

String nombreZona(const char* puerta) {
  String p = puerta;
  int guion = p.lastIndexOf('-');
  return guion >= 0 ? "Exit " + p.substring(guion + 1) : "Exit";
}

void actualizarLeds() {
  float t = totalCarrito();
  bool cercaDelLimite = presupuesto > 0 && t > presupuesto * 0.9;
  digitalWrite(LED_1, (estado == EN_SESION || estado == PAGADO) && !pesoNoCoincide);
  digitalWrite(LED_2, estado == ESPERANDO_PAGO || pesoNoCoincide || cercaDelLimite || modoRetirar);
  digitalWrite(LED_3, estado == BLOQUEADO);
}

void imprimirCarrito() {
  Serial.println("------ CARRITO ------");
  for (int i = 0; i < N_PRODUCTOS; i++) {
    if (catalogo[i].cantidad > 0) {
      Serial.printf("%d x %-10s S/ %.2f\n", catalogo[i].cantidad, catalogo[i].nombre, catalogo[i].precio * catalogo[i].cantidad);
    }
  }
  Serial.printf("TOTAL: S/ %.2f | Presupuesto: S/ %.2f | Saldo tarjeta: S/ %.2f\n", totalCarrito(), presupuesto, saldo);
}

// ------------------------------ QR ------------------------------
int qrOrigenX = 0;
void dibujarModulosQR(esp_qrcode_handle_t qr) {
  int n = esp_qrcode_get_size(qr);
  int escala = (n * 2 <= 60) ? 2 : 1;
  int desplazamiento = (64 - n * escala) / 2;
  for (int y = 0; y < n; y++) {
    for (int x = 0; x < n; x++) {
      if (esp_qrcode_get_module(qr, x, y)) {
        oled.fillRect(qrOrigenX + desplazamiento + x * escala, desplazamiento + y * escala, escala, escala, SSD1306_BLACK);
      }
    }
  }
}

void dibujarQR(const char* texto) {
  oled.fillRect(qrOrigenX, 0, 64, 64, SSD1306_WHITE);
  esp_qrcode_config_t cfg = ESP_QRCODE_CONFIG_DEFAULT();
  cfg.display_func = dibujarModulosQR;
  cfg.max_qrcode_version = 3;
  esp_qrcode_generate(&cfg, texto);
}

// ===================== PANTALLA (UI) =====================
// Iconos de 8x8 (1 = pixel encendido)
const uint8_t ICONO_CARRITO[] PROGMEM = {0x80, 0xFE, 0x42, 0x42, 0x3E, 0x00, 0x24, 0x00};
const uint8_t ICONO_WIFI[]    PROGMEM = {0x00, 0x3C, 0x42, 0x99, 0x24, 0x00, 0x18, 0x18};
const uint8_t ICONO_NUBE_OK[] PROGMEM = {0x00, 0x18, 0x3C, 0x7E, 0xFF, 0xFF, 0x7E, 0x00};
const uint8_t ICONO_CHECK[]   PROGMEM = {0x00, 0x01, 0x03, 0x86, 0xCC, 0x78, 0x30, 0x00};
const uint8_t ICONO_CANDADO[] PROGMEM = {0x3C, 0x42, 0x42, 0xFF, 0xE7, 0xE7, 0xFF, 0x00};
const uint8_t ICONO_CELULAR[] PROGMEM = {0x3C, 0x24, 0x24, 0x24, 0x24, 0x3C, 0x3C, 0x00};
const uint8_t ICONO_QR[]      PROGMEM = {0xED, 0xA9, 0xED, 0x02, 0xBD, 0x0A, 0xED, 0xA7};
const uint8_t ICONO_MENOS[]   PROGMEM = {0x00, 0x00, 0x00, 0x7E, 0x7E, 0x00, 0x00, 0x00};
const uint8_t ICONO_AYUDA[]   PROGMEM = {0x3C, 0x66, 0x06, 0x0C, 0x18, 0x00, 0x18, 0x18};
const uint8_t ICONO_TARJETA[] PROGMEM = {0x00, 0xFF, 0x81, 0xFF, 0x81, 0xB9, 0xFF, 0x00};
const uint8_t* ICONOS_MENU[] = {ICONO_CARRITO, ICONO_CELULAR, ICONO_QR, ICONO_MENOS, ICONO_AYUDA, ICONO_TARJETA};

// Texto centrado en x (ancho de letra = 6 * tamano)
void textoCentrado(const String& texto, int y, int tamano) {
  int ancho = texto.length() * 6 * tamano;
  oled.setTextSize(tamano);
  oled.setCursor(max(0, (128 - ancho) / 2), y);
  oled.print(texto);
}

// Barra superior: carrito + estado del Wi-Fi y del servidor
void barraSuperior(const char* titulo) {
  oled.fillRect(0, 0, 128, 11, SSD1306_WHITE);
  oled.setTextSize(1);
  oled.setTextColor(SSD1306_BLACK);
  oled.drawBitmap(2, 1, ICONO_CARRITO, 8, 8, SSD1306_BLACK);
  oled.setCursor(13, 2);
  oled.print(titulo);
  oled.drawBitmap(105, 1, ICONO_WIFI, 8, 8, SSD1306_BLACK);
  if (!wifiOk) oled.drawLine(104, 9, 113, 0, SSD1306_BLACK);
  if (apiOk) {
    oled.drawBitmap(117, 1, ICONO_NUBE_OK, 8, 8, SSD1306_BLACK);
  } else if ((millis() / 400) % 2 == 0) {
    oled.drawBitmap(117, 1, ICONO_NUBE_OK, 8, 8, SSD1306_BLACK);   // parpadea: conectando
  }
  oled.setTextColor(SSD1306_WHITE);
}

// Linea inferior: normal o invertida (para avisos importantes)
void barraInferior(const String& texto, bool importante) {
  if (importante) {
    oled.fillRect(0, 53, 128, 11, SSD1306_WHITE);
    oled.setTextColor(SSD1306_BLACK);
  } else {
    oled.drawFastHLine(0, 52, 128, SSD1306_WHITE);
    oled.setTextColor(SSD1306_WHITE);
  }
  oled.setTextSize(1);
  String corto = texto.length() > 21 ? texto.substring(0, 21) : texto;
  oled.setCursor(max(0, (int)(128 - corto.length() * 6) / 2), 55);
  oled.print(corto);
  oled.setTextColor(SSD1306_WHITE);
}

void pantallaCompra(float t) {
  barraSuperior(CART_ID);
  char texto[24];
  snprintf(texto, sizeof(texto), "S/ %.2f", t);
  textoCentrado(texto, 16, 2);

  oled.setTextSize(1);
  int n = cantidadCarrito();
  snprintf(texto, sizeof(texto), n == 1 ? "1 producto" : "%d productos", n);
  if (presupuesto > 0) {
    oled.setCursor(0, 35);
    oled.print(texto);
    snprintf(texto, sizeof(texto), "de S/%.0f", presupuesto);
    oled.setCursor(128 - strlen(texto) * 6, 35);
    oled.print(texto);
    int ancho = (int)min(124.0f, 124.0f * t / presupuesto);
    oled.drawRoundRect(0, 44, 128, 6, 2, SSD1306_WHITE);
    oled.fillRect(2, 46, ancho, 2, SSD1306_WHITE);
  } else {
    textoCentrado(texto, 37, 1);
  }

  if (millis() < avisoHasta) barraInferior(aviso, true);
  else if (pesoNoCoincide) barraInferior("! PESO NO COINCIDE", true);
  else if (modoRetirar) barraInferior("QUITAR: pase producto", true);
  else if (ultimoProducto.length() && millis() - ultimaInteraccion < 8000) barraInferior(ultimoProducto, false);
  else barraInferior(n ? "Joystick: abrir menu" : "Acerque un producto", false);
}

void pantallaQR(const char* contenido, const char* titulo, const char* linea1, const char* linea2, const char* linea3) {
  dibujarQR(contenido);
  oled.setTextSize(1);
  oled.fillRect(66, 0, 62, 11, SSD1306_WHITE);
  oled.setTextColor(SSD1306_BLACK);
  oled.setCursor(66 + (62 - strlen(titulo) * 6) / 2, 2);
  oled.print(titulo);
  oled.setTextColor(SSD1306_WHITE);
  oled.setCursor(68, 16); oled.print(linea1);
  oled.setCursor(68, 26); oled.print(linea2);
  oled.setCursor(68, 36); oled.print(linea3);
  oled.drawFastHLine(66, 50, 62, SSD1306_WHITE);
  oled.setCursor(70, 55); oled.print("OK=volver");
}

void pantallaMenu() {
  oled.fillRect(0, 0, 128, 11, SSD1306_WHITE);
  oled.setTextSize(1);
  oled.setTextColor(SSD1306_BLACK);
  oled.setCursor(3, 2);
  oled.print(USAR_EJES_JOYSTICK ? "MENU" : "Clic:sig Mant:OK");
  char pagina[8];
  snprintf(pagina, sizeof(pagina), "%d/%d", opcion + 1, N_OPCIONES);
  oled.setCursor(125 - strlen(pagina) * 6, 2);
  oled.print(pagina);

  const int VISIBLES = 4;
  int primera = opcion < VISIBLES ? 0 : opcion - VISIBLES + 1;
  for (int k = 0; k < VISIBLES && primera + k < N_OPCIONES; k++) {
    int i = primera + k;
    int y = 13 + k * 13;
    bool elegida = i == opcion;
    if (elegida) oled.fillRoundRect(0, y, 122, 12, 3, SSD1306_WHITE);
    uint16_t color = elegida ? SSD1306_BLACK : SSD1306_WHITE;
    oled.drawBitmap(4, y + 2, ICONOS_MENU[i], 8, 8, color);
    oled.setTextColor(color);
    oled.setCursor(16, y + 2);
    oled.print(OPCIONES[i]);
  }
  // Barra de desplazamiento
  oled.drawFastVLine(125, 13, 51, SSD1306_WHITE);
  int alto = 51 * VISIBLES / N_OPCIONES;
  int y = 13 + (51 - alto) * primera / max(1, N_OPCIONES - VISIBLES);
  oled.fillRect(124, y, 3, alto, SSD1306_WHITE);
  oled.setTextColor(SSD1306_WHITE);
}

void pantallaSaldo() {
  barraSuperior("Mi tarjeta");
  oled.drawBitmap(4, 20, ICONO_TARJETA, 8, 8, SSD1306_WHITE);
  oled.setTextSize(1);
  oled.setCursor(16, 20);
  oled.print("Saldo disponible");
  char texto[16];
  snprintf(texto, sizeof(texto), "S/ %.2f", saldo);
  textoCentrado(texto, 32, 2);
  barraInferior("OK = volver", false);
}

void pantallaPagado() {
  barraSuperior(CART_ID);
  oled.fillCircle(18, 31, 12, SSD1306_WHITE);
  oled.drawLine(12, 31, 16, 36, SSD1306_BLACK);
  oled.drawLine(12, 32, 16, 37, SSD1306_BLACK);
  oled.drawLine(16, 36, 24, 26, SSD1306_BLACK);
  oled.drawLine(16, 37, 24, 27, SSD1306_BLACK);
  oled.setTextSize(2);
  oled.setCursor(38, 18);
  oled.print("PAGADO");
  oled.setTextSize(1);
  oled.setCursor(38, 37);
  oled.print("con " + medioPago);
  barraInferior(paseUsado ? "Gracias, vuelva!" : "Ya puede salir", false);
}

void pantallaBloqueado() {
  oled.fillScreen(SSD1306_WHITE);
  oled.setTextColor(SSD1306_BLACK);
  // Candado grande
  oled.fillRoundRect(54, 13, 20, 15, 2, SSD1306_BLACK);
  oled.drawRoundRect(58, 4, 12, 14, 5, SSD1306_BLACK);
  oled.drawRoundRect(59, 5, 10, 12, 4, SSD1306_BLACK);
  oled.fillRect(63, 18, 2, 6, SSD1306_WHITE);
  textoCentrado("BLOQUEADO", 32, 1);
  oled.setTextSize(1);
  textoCentrado("Pague con la app o", 44, 1);
  textoCentrado("llame al supervisor", 54, 1);
  oled.setTextColor(SSD1306_WHITE);
}

void pantallaInicio(const char* linea) {
  oled.clearDisplay();
  oled.setTextColor(SSD1306_WHITE);
  oled.fillRoundRect(52, 4, 24, 20, 4, SSD1306_WHITE);
  oled.drawBitmap(60, 10, ICONO_CARRITO, 8, 8, SSD1306_BLACK);
  textoCentrado("INNOVA CARTY", 30, 1);
  textoCentrado("Smart Cart v5.5", 41, 1);
  textoCentrado(linea, 54, 1);
  oled.display();
}

void dibujarPantalla() {
  oled.clearDisplay();
  oled.setTextColor(SSD1306_WHITE);
  float t = totalCarrito();
  char texto[48];

  if (estado == BLOQUEADO) {
    pantallaBloqueado();
  } else if (pantalla == P_MENU) {
    pantallaMenu();
  } else if (pantalla == P_QR_VINCULAR) {
    snprintf(texto, sizeof(texto), "INNOVACARTY|%s|LINK", CART_ID);
    pantallaQR(texto, "VINCULAR", "Abre la", "app y", "escanea");
  } else if (pantalla == P_SALDO) {
    pantallaSaldo();
  } else if (estado == ESPERANDO_PAGO) {
    char total[16];
    snprintf(texto, sizeof(texto), "INNOVACARTY|%s|PAY|%.2f", CART_ID, t);
    snprintf(total, sizeof(total), "S/ %.2f", t);
    pantallaQR(texto, "PAGAR", total, "QR en app", "o tarjeta");
  } else if (estado == PAGADO) {
    pantallaPagado();
  } else {
    pantallaCompra(t);
  }
  oled.display();
}
// =================== FIN PANTALLA (UI) ===================

// ------------------------------ ACCIONES ------------------------------
void marcarPagado(const String& medio) {
  estado = PAGADO;
  pagadoEn = millis();
  paseUsado = false;
  medioPago = medio;
  modoRetirar = false;
  vaciarCarritoGuardado();
  bips(2, 120);
  Serial.println(">> PAGADO con " + medio);
}

void irAPagar() {
  if (totalCarrito() <= 0) { avisoBreve("Carrito vacio", 2000); bip(300); return; }
  if (pesoNoCoincide) { avisoBreve("Peso no coincide", 2000); bips(3, 90); return; }
  estado = ESPERANDO_PAGO;
  pantalla = P_PRINCIPAL;
  modoRetirar = false;
  bip(80);
  enviarEvento("CHECKOUT", String(totalCarrito(), 2), "");
  Serial.println(">> Esperando pago (QR en pantalla)");
}

void cancelarPago() {
  estado = EN_SESION;
  bip(80);
  enviarEvento("CHECKOUT_CANCELLED", "", "");
}

void pagarConTarjeta() {
  float t = totalCarrito();
  if (t <= 0) { avisoBreve("Carrito vacio", 2000); bip(300); return; }
  if (pesoNoCoincide) { avisoBreve("Peso no coincide", 2000); bips(3, 90); return; }
  if (saldo < t) {
    avisoBreve("SIN SALDO", 3000);
    bips(3, 150);
    Serial.printf(">> Saldo insuficiente: S/ %.2f (falta S/ %.2f)\n", saldo, t - saldo);
    return;
  }
  saldo -= t;
  guardarSaldo();
  marcarPagado("Tarjeta");
  enviarEvento("CARD_PAYMENT", String(t, 2), "");
  Serial.printf(">> Pago con tarjeta S/ %.2f | Saldo: S/ %.2f\n", t, saldo);
}

void pedirAyuda() {
  avisoBreve("Ayuda en camino", 2000);
  bips(2, 90);
  enviarEvento("HELP", "Boton del carrito", "");
}

void bloquear(const char* puerta) {
  estado = BLOQUEADO;
  servidorVioBloqueo = false;
  moverServo(ANGULO_BLOQUEO);
  bips(3, 200);
  enviarEvento("GEOFENCE", puerta, nombreZona(puerta));
  Serial.printf(">> BLOQUEADO en %s (sin pagar)\n", puerta);
}

void desbloquear(const char* quien, bool avisarServidor) {
  estado = EN_SESION;
  graciaHasta = millis() + GRACIA_SUPERVISOR_MS;
  servidorVioBloqueo = false;
  moverServo(ANGULO_LIBRE);
  bips(1, 400);
  avisoBreve("Desbloqueado", 3000);
  if (avisarServidor) enviarEvento("LOCAL_UNLOCK", quien, "");
  Serial.printf(">> DESBLOQUEADO por %s (30 s de gracia)\n", quien);
}

void finalizarSesion() {
  for (int i = 0; i < N_PRODUCTOS; i++) catalogo[i].cantidad = 0;
  estado = EN_SESION;
  modoRetirar = false;
  ultimoProducto = "";
  presupuesto = 0;
  paseUsado = false;
  esperandoCierre = true;
  pesoNoCoincide = false;
  vaciarCarritoGuardado();
  enviarEvento("EXIT", "", "");
  enviarEstadoAhora();
  Serial.println(">> Sesion terminada. Carrito listo para otro cliente.");
}

void revisarPresupuesto(float antes) {
  if (presupuesto <= 0) return;
  float t = totalCarrito();
  if (t > presupuesto && antes <= presupuesto) { avisoBreve("Sobre presupuesto!", 3000); bips(3, 150); }
  else if (t > presupuesto * 0.9 && antes <= presupuesto * 0.9) { avisoBreve("Cerca del limite", 3000); bips(2, 90); }
}

void procesarEtiqueta(const String& uid) {
  Serial.println("Etiqueta: " + uid);

  if (uid == LLAVERO_SUPERVISOR) {
    if (estado == BLOQUEADO) desbloquear("llavero", true);
    else if (pesoNoCoincide) { enviarEvento("LOCAL_UNLOCK", "llavero", ""); avisoBreve("Revisado", 2000); bip(200); }
    else { avisoBreve("Supervisor", 2000); bip(80); }
    return;
  }
  if (estado == BLOQUEADO) { bips(2, 60); return; }

  if (uid == TARJETA_PAGO) {
    if (estado == PAGADO) { avisoBreve("Ya pagado", 2000); bip(80); }
    else pagarConTarjeta();
    return;
  }
  if (estado == PAGADO) { avisoBreve("Ya pagado", 2000); bip(300); return; }

  int idx = -1;
  for (int i = 0; i < N_PRODUCTOS; i++) if (uid == catalogo[i].uid) idx = i;
  if (idx < 0) {
    avisoBreve("No registrado", 2000);
    bips(2, 60);
    enviarEvento("UNKNOWN_TAG", uid, "");
    return;
  }

  float antes = totalCarrito();
  if (modoRetirar) {
    if (catalogo[idx].cantidad > 0) {
      catalogo[idx].cantidad--;
      ultimoProducto = String("- ") + catalogo[idx].nombre;
      bip(150);
    } else {
      avisoBreve("No esta en carrito", 2000);
      bips(2, 60);
      return;
    }
    modoRetirar = false;
  } else {
    catalogo[idx].cantidad++;
    ultimoProducto = String("+ ") + catalogo[idx].nombre + " S/" + String(catalogo[idx].precio, 2);
    bip(80);
  }
  ultimaInteraccion = millis();
  pantalla = P_PRINCIPAL;
  if (estado == ESPERANDO_PAGO) estado = EN_SESION;   // cambio el carrito: vuelve a armar
  revisarPresupuesto(antes);
  guardarCarrito();
  imprimirCarrito();
  programarEstado();
}

// --------------------------- SERVIDOR ---------------------------
void aplicarServidor() {
  static uint32_t vistas = 0;
  char est[16];
  float pre;
  xSemaphoreTake(mutexRed, portMAX_DELAY);
  bool hayNueva = respuestasServidor != vistas;
  vistas = respuestasServidor;
  strncpy(est, estadoServidor, sizeof(est));
  pre = presupuestoServidor;
  xSemaphoreGive(mutexRed);
  if (!hayNueva) return;

  if (esperandoCierre) {
    if (strcmp(est, "PAID") == 0) return;      // aun no procesa el EXIT
    esperandoCierre = false;
  }
  if (pre >= 0 && estado != PAGADO) presupuesto = pre;

  bool antesPeso = pesoNoCoincide;
  pesoNoCoincide = strcmp(est, "DISCREPANCY") == 0;
  if (pesoNoCoincide && !antesPeso) { bips(3, 100); Serial.println(">> El servidor dice: PESO NO COINCIDE"); }

  if (estado == BLOQUEADO) {
    if (strcmp(est, "LOCKED") == 0) servidorVioBloqueo = true;
    else if (servidorVioBloqueo) desbloquear("consola/app", false);
    return;
  }
  if (strcmp(est, "PAID") == 0 && (estado == EN_SESION || estado == ESPERANDO_PAGO) && totalCarrito() > 0) {
    marcarPagado("App");
  }
}

// ---------------------------- PUERTA ----------------------------
void revisarPuerta() {
  int rssi;
  char puerta[24];
  portENTER_CRITICAL(&muxPuerta);
  rssi = rssiPromedio;
  strncpy(puerta, puertaCercana, sizeof(puerta));
  portEXIT_CRITICAL(&muxPuerta);

  bool enZona = rssi > UMBRAL_ZONA_SALIDA;
  bool lejos = rssi < UMBRAL_LEJOS;

  if (estado == PAGADO) {
    if (enZona && !paseUsado) { paseUsado = true; bip(60); }
    if (paseUsado && lejos) finalizarSesion();
    else if (millis() - pagadoEn > VIGENCIA_PAGO_MS) { Serial.println(">> Pase vencido"); finalizarSesion(); }
    return;
  }
  if (estado != BLOQUEADO && enZona && totalCarrito() > 0 && millis() > graciaHasta) bloquear(puerta);
}

// RFID: si el lector se reinicio (vibracion del carrito o un cable que parpadea),
// sigue respondiendo pero con la antena apagada y no lee. Cada 5 s se revisa y,
// si la antena esta apagada, se vuelve a iniciar el lector.
void revisarLector() {
  static unsigned long ultima = 0;
  if (millis() - ultima < 5000) return;
  ultima = millis();
  byte version = rfid.PCD_ReadRegister(MFRC522::VersionReg);
  if (version == 0x00 || version == 0xFF) {
    Serial.println("[RFID] El lector no responde: revisa los cables SPI y su 3.3V");
    return;
  }
  byte antena = rfid.PCD_ReadRegister(MFRC522::TxControlReg);
  if ((antena & 0x03) != 0x03) {
    rfid.PCD_Init();
    Serial.println("[RFID] Lector reiniciado: la antena estaba apagada");
  }
}

// ---------------------------- BOTONES ----------------------------
Boton boton = {BOTON, 0, false, false};
Boton joystick = {JOY_SW, 0, false, false};

// 0 = nada, 1 = pulsacion corta (al soltar, menos de 1 s),
// 3 = mantenida 1 s (una vez), 2 = pulsacion larga (a los 3 s)
int leerBoton(Boton& b) {
  bool presionado = digitalRead(b.pin) == LOW;
  int resultado = 0;
  if (presionado && !b.antes) { b.desde = millis(); b.largoHecho = false; b.medioHecho = false; }
  if (presionado && !b.medioHecho && millis() - b.desde > PULSACION_MEDIA_MS) { b.medioHecho = true; resultado = 3; }
  if (presionado && !b.largoHecho && millis() - b.desde > PULSACION_LARGA_MS) { b.largoHecho = true; resultado = 2; }
  if (!presionado && b.antes && !b.medioHecho && millis() - b.desde > 40) resultado = 1;
  b.antes = presionado;
  return resultado;
}

// Joystick calibrado al encender: el centro se mide con el joystick quieto
int centroX = 2048, centroY = 2048;

int leerPromedio(int pin) {
  long suma = 0;
  for (int i = 0; i < 8; i++) suma += analogRead(pin);
  return suma / 8;
}

void calibrarJoystick() {
  long sx = 0, sy = 0;
  for (int i = 0; i < 32; i++) { sx += analogRead(JOY_VRX); sy += analogRead(JOY_VRY); delay(5); }
  centroX = sx / 32;
  centroY = sy / 32;
  // Si la lectura no tiene sentido (cable suelto), se usa el centro teorico
  if (centroX < 300 || centroX > 3800) centroX = 2048;
  if (centroY < 300 || centroY > 3800) centroY = 2048;
  Serial.printf("Joystick calibrado: centro X=%d Y=%d\n", centroX, centroY);
}

// Joystick: -1 = arriba/izquierda, +1 = abajo/derecha, 0 = al centro
// Solo cuenta como movimiento si pasa la mitad del camino hacia un extremo
// y se mantiene 200 ms seguidos (filtra los saltos de un contacto flojo).
// Con USAR_EJES_JOYSTICK = false los ejes se ignoran.
int leerDireccion() {
  if (!USAR_EJES_JOYSTICK) return 0;
  static int candidata = 0;
  static unsigned long desde = 0;
  int vy = leerPromedio(JOY_VRY);
  int vx = leerPromedio(JOY_VRX);
  int dir = 0;
  if (vy < centroY / 2 || vx < centroX / 2) dir = -1;
  else if (vy > centroY + (4095 - centroY) / 2 || vx > centroX + (4095 - centroX) / 2) dir = 1;
  if (dir != candidata) { candidata = dir; desde = millis(); }
  return (millis() - desde >= 200) ? dir : 0;
}

// Un paso por cada movimiento (y repite cada 350 ms si se mantiene)
int pasoJoystick() {
  static int anterior = 0;
  static unsigned long desde = 0;
  int dir = leerDireccion();
  int paso = 0;
  if (dir != 0 && (anterior == 0 || millis() - desde > 350)) {
    paso = dir;
    desde = millis();
  }
  anterior = dir;
  return paso;
}

void abrirMenu() {
  pantalla = P_MENU;
  opcion = 0;
  ultimaInteraccion = millis();
  bip(30);
}

void elegirOpcion() {
  bip(40);
  pantalla = P_PRINCIPAL;
  switch (opcion) {
    case 0: break;                                   // Ver mi compra
    case 1: pantalla = P_QR_VINCULAR; break;         // Vincular app (QR)
    case 2:                                          // Pagar (QR)
      if (estado == PAGADO) avisoBreve("Ya pagado", 2000);
      else irAPagar();
      break;
    case 3:                                          // Quitar producto
      if (estado != EN_SESION || cantidadCarrito() == 0) { avisoBreve("Carrito vacio", 2000); break; }
      modoRetirar = true;
      avisoBreve("Acerque para retirar", 3000);
      break;
    case 4: pedirAyuda(); break;                     // Pedir ayuda
    case 5: pantalla = P_SALDO; break;               // Saldo tarjeta
  }
  ultimaInteraccion = millis();
}

void revisarBotones() {
  // Boton: corto = pedir ayuda | 3 s = ir a pagar (o cancelar el pago)
  int b = leerBoton(boton);
  if (b == 1) pedirAyuda();
  if (b == 2) {
    if (estado == EN_SESION) irAPagar();
    else if (estado == ESPERANDO_PAGO) cancelarPago();
  }

  int j = leerBoton(joystick);
  int paso = pasoJoystick();
  if (j != 0 || paso != 0) ultimaInteraccion = millis();

  if (estado == BLOQUEADO) {
    pantalla = P_PRINCIPAL;
    if (j == 2) desbloquear("joystick (demo)", true);   // 3 s apretado: solo para la demo
    return;
  }

  switch (pantalla) {
    case P_PRINCIPAL:
      if (estado == ESPERANDO_PAGO) {
        if (j == 1) cancelarPago();                     // [OK] volver a la compra
      } else if (j == 1 && modoRetirar) {
        modoRetirar = false;
        avisoBreve("Modo agregar", 2000);
      } else if (j == 1 || paso != 0) {
        abrirMenu();
      }
      break;
    case P_MENU:
      if (paso != 0) {
        opcion = (opcion + paso + N_OPCIONES) % N_OPCIONES;
        bip(15);
      }
      if (USAR_EJES_JOYSTICK) {
        if (j == 1) elegirOpcion();
      } else {
        if (j == 1) { opcion = (opcion + 1) % N_OPCIONES; bip(15); }   // click: siguiente opcion
        if (j == 3) elegirOpcion();                                     // mantener 1 s: elegir
      }
      break;
    case P_QR_VINCULAR:
    case P_SALDO:
      if (j == 1) { pantalla = P_PRINCIPAL; bip(30); }
      break;
  }

  // Sin tocar nada: el menu se cierra (el QR de vincular dura mas)
  unsigned long limite = pantalla == P_QR_VINCULAR ? 45000 : 15000;
  if (pantalla != P_PRINCIPAL && millis() - ultimaInteraccion > limite) pantalla = P_PRINCIPAL;
}

// ---------------------------- BALANZA ----------------------------
void leerBalanza() {
  if (!balanzaOk || millis() - ultimaLecturaPeso < 250 || !balanza.is_ready()) return;
  ultimaLecturaPeso = millis();
  float g = balanza.get_units(1);
  if (fabs(g - lecturaAnterior) > 15) estableDesde = millis();
  lecturaAnterior = g;
  if (millis() - estableDesde > 1500) {
    pesoEstable = max(0, (int)lround(g));
    if (abs(pesoEstable - pesoEnviado) > 25) {
      pesoEnviado = pesoEstable;
      Serial.printf("Peso estable: %d g\n", pesoEstable);
      if (estadoProgramadoEn == 0) estadoProgramadoEn = millis() + 300;
    }
  }
}

// ---------------------------- COMANDOS ----------------------------
void ejecutarComando(String c) {
  c.trim();
  c.toLowerCase();
  if (c.startsWith("recargar")) {
    float monto = c.substring(8).toFloat();
    if (monto > 0) { saldo += monto; guardarSaldo(); }
    Serial.printf("Saldo de la tarjeta: S/ %.2f\n", saldo);
  } else if (c == "saldo") {
    Serial.printf("Saldo de la tarjeta: S/ %.2f\n", saldo);
  } else if (c == "saldo cero") {
    saldo = 0; guardarSaldo();
    Serial.println("Saldo en S/ 0.00");
  } else if (c == "estado") {
    imprimirCarrito();
    Serial.printf("Estado local: %d | WiFi: %s (%s) | API: %s | servidor: %s | RSSI puerta: %d\n",
                  estado, wifiOk ? "si" : "no", WiFi.SSID().c_str(), apiOk ? "ok" : "no", estadoServidor, rssiPromedio);
    Serial.printf("Joystick centro X=%d Y=%d | ", centroX, centroY);
    Serial.printf("Joystick VRx=%d VRy=%d SW=%s | RAM libre: %u | bloque max: %u\n", analogRead(JOY_VRX), analogRead(JOY_VRY),
                  digitalRead(JOY_SW) == LOW ? "apretado" : "suelto", (unsigned)ESP.getFreeHeap(), (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
    Serial.printf("Encendido hace %lu min | Ultimo reinicio: %s | RAM minima: %u\n",
                  millis() / 60000, motivoReinicio(), (unsigned)ESP.getMinFreeHeap());
  } else if (c == "tara" && balanzaOk) {
    balanza.tare(20);
    Serial.println("Balanza en cero");
  } else if (c == "qr") {
    pantalla = P_QR_VINCULAR;
    ultimaInteraccion = millis();
  } else if (c == "menu") {
    abrirMenu();
  } else if (c == "calibrar") {
    calibrarJoystick();
  } else if (c.length()) {
    Serial.println("Comandos: recargar N | saldo | saldo cero | estado | tara | qr | menu | calibrar");
  }
}

void leerComandos() {
  static String linea;
  while (Serial.available()) {
    char ch = Serial.read();
    if (ch == '\n') { ejecutarComando(linea); linea = ""; }
    else if (ch != '\r') linea += ch;
  }
}

// ------------------------------ SETUP ------------------------------
void setup() {
  Serial.begin(115200);
  delay(300);
  Serial.println("\n=== INNOVA CARTY v5.5 (Wi-Fi + backend + menu) ===");
  Serial.printf("Motivo del reinicio: %s\n", motivoReinicio());

  pinMode(LED_1, OUTPUT); pinMode(LED_2, OUTPUT); pinMode(LED_3, OUTPUT);
  pinMode(BUZZER, OUTPUT);
  pinMode(BOTON, INPUT_PULLUP);
  pinMode(JOY_SW, INPUT_PULLUP);
  calibrarJoystick();                  // no tocar el joystick al encender
  ledcAttach(SERVO_PIN, 50, 16);
  moverServo(ANGULO_LIBRE);

  prefs.begin("innova", false);
  saldo = prefs.getFloat("saldo", SALDO_INICIAL);

  Wire.begin(OLED_SDA, OLED_SCL);
  if (!oled.begin(SSD1306_SWITCHCAPVCC, 0x3C)) oled.begin(SSD1306_SWITCHCAPVCC, 0x3D);
  pantallaInicio("Conectando...");

  SPI.begin(18, 19, 23, RFID_SS);
  rfid.PCD_Init();

  if (USAR_BALANZA) {
    balanza.begin(HX_DT, HX_SCK);
    if (balanza.wait_ready_timeout(2000)) {
      balanza.set_scale(FACTOR_CALIBRACION);
      balanza.tare(20);
      balanzaOk = true;
      pesoEnviado = 0;
      Serial.println("Balanza lista (carrito vacio = 0 g)");
    } else {
      Serial.println("Balanza NO responde: revisa DT=16, SCK=4 y la soldadura");
    }
  }

  mutexRed = xSemaphoreCreateMutex();
  colaEventos = xQueueCreate(10, sizeof(EventoRed));
  strcpy(bufEstado, "{\"items\":[],\"measuredWeight\":-1}");
  if (recuperarCarrito()) {
    Serial.println(">> Carrito recuperado despues del reinicio:");
    imprimirCarrito();
    avisoBreve("Carrito recuperado", 4000);
    enviarEstadoAhora();
  }
  WiFi.mode(WIFI_STA);
  wifiMulti.addAP(WIFI1_SSID, WIFI1_PASS);
  wifiMulti.addAP(WIFI2_SSID, WIFI2_PASS);

  // Solo usamos BLE: liberar la memoria del Bluetooth clasico deja RAM para el HTTPS
  esp_bt_controller_mem_release(ESP_BT_MODE_CLASSIC_BT);
  NimBLEDevice::init("");
  scanner = NimBLEDevice::getScan();
  scanner->setScanCallbacks(&callbackEscaneo, true);
  scanner->setActiveScan(true);
  scanner->setInterval(100);      // deja tiempo de radio para el Wi-Fi
  scanner->setWindow(50);
  scanner->setMaxResults(0);      // no guarda la lista de equipos: ahorra RAM

  xTaskCreatePinnedToCore(tareaPuerta, "puerta", 4096, nullptr, 1, nullptr, 0);
  xTaskCreatePinnedToCore(tareaRed, "red", 12288, nullptr, 1, nullptr, 0);
  Serial.printf("RAM libre: %u bytes | bloque max: %u\n", (unsigned)ESP.getFreeHeap(), (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));

  Serial.printf("Saldo de la tarjeta: S/ %.2f\n", saldo);
  Serial.println("Comandos: recargar N | saldo | saldo cero | estado | tara | qr | menu | calibrar");
}

// ------------------------------ LOOP ------------------------------
unsigned long ultimaPantalla = 0, ultimaAlarma = 0;

void loop() {
  leerComandos();
  revisarBotones();
  leerBalanza();
  aplicarServidor();
  revisarPuerta();
  revisarLector();

  if (estadoProgramadoEn && millis() >= estadoProgramadoEn) enviarEstadoAhora();

  if (estado == BLOQUEADO && millis() - ultimaAlarma > 3000) {
    ultimaAlarma = millis();
    bips(2, 120);
  }

  if (rfid.PICC_IsNewCardPresent() && rfid.PICC_ReadCardSerial()) {
    String uid = "";
    for (byte i = 0; i < rfid.uid.size; i++) {
      if (rfid.uid.uidByte[i] < 0x10) uid += "0";
      uid += String(rfid.uid.uidByte[i], HEX);
    }
    uid.toUpperCase();
    rfid.PICC_HaltA();
    if (!(uid == ultimoUid && millis() - ultimoUidEn < 1500)) procesarEtiqueta(uid);
    ultimoUid = uid;
    ultimoUidEn = millis();
  }

  static unsigned long ultimoReporteRam = 0;
  if (millis() - ultimoReporteRam > 60000) {
    ultimoReporteRam = millis();
    Serial.printf("[RAM] %lu min | libre: %u | minima: %u | bloque max: %u\n", millis() / 60000,
                  (unsigned)ESP.getFreeHeap(), (unsigned)ESP.getMinFreeHeap(), (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
  }

  actualizarLeds();
  if (millis() - ultimaPantalla > 200) {
    ultimaPantalla = millis();
    dibujarPantalla();
  }
}
