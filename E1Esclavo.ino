

/*
 * E1 – Rack Monitor (ESP32 + Modbus TCP)
 * Bruno – 2025
 *
 * Sensores:
 *  - DI1 LightCup lateral IZQ  → Coil 0
 *  - DI2 LightCup lateral DER  → Coil 1
 *  - DI3 Tilt manija frontal   → Coil 2
 *  - DI4 Botón mantenimiento   → Coil 3
 *  - NTC KY-013 (ADC34)        → IREG/HREG (mapa abajo)
 *
 * Mapa Modbus:
 *  Coils (Fn01):
 *    0..3  → DI1..DI4
 *  Input Registers (Fn04):
 *    0     → Rntc (kΩ ×10)     ej: 10.0 kΩ → 100
 *    1     → Temp (°C ×10)     ej: 25.6 °C → 256  (signed 16-bit)
 *    2     → ADC raw (0..4095)
 *  Holding Registers (Fn03):
 *    0     → Bitmask DI [b0..b3]
 *    1..3  → Espejo de IREG 0..2 (compatibilidad)
 */

#include <WiFi.h>
#include <ModbusIP_ESP8266.h>
#include <math.h>

// ── Modbus TCP ────────────────────────────────────────────────────
ModbusIP mb;   // Servidor Modbus TCP (puerto 502

// ── Red (IP estática) ────────────────────────────────────────────
//IPAddress ip(10,36,239,100), gw(10,36,236,2), mask(255,255,252,0), dns(8,8,8,8);
IPAddress ip(192,168,1,100), gw(192,168,1,1), mask(255,255,255,0), dns(8,8,8,8);
const char* ssid = "RODRIGUEZ_";
const char* pass = "Renata2350";

// ── Pines ─────────────────────────────────────────────────────────
const int PIN_DI1 = 23;  // LightCup IZQ
const int PIN_DI2 = 22;  // LightCup DER
const int PIN_DI3 = 21;  // Tilt manija
const int PIN_DI4 = 19;  // Botón
const int PIN_NTC = 34;  // ADC1 (input-only) – KY-013 S (Señal)

// ── ADC/NTC constantes ───────────────────────────────────────────
const float VCC   = 3.30f;
const int   ADCMX = 4095;

// KY-013 típico: Rref ~10 kΩ (SMD “103”), NTC 10 kΩ @25 °C
const float Rref  = 10000.0f;   // resistencia fija del divisor (ohm)
const float R0    = 100000.0f;   // NTC @25 °C (ohm)
const float BETA  = 3950.0f;    // Beta estándar (si tu PDF trae otros, cámbialo)
const float T0K   = 298.15f;    // 25 °C en Kelvin

// ── Utils ─────────────────────────────────────────────────────────
int readADCavg(int pin, int n=8) {
  uint32_t s = 0;
  for (int i=0; i<n; i++) { s += analogRead(pin); delayMicroseconds(200); }
  return s / n;
}

bool readDI(uint8_t pin) { // activo en LOW con simple debounce
  bool a = (digitalRead(pin) == LOW);
  delay(3);
  bool b = (digitalRead(pin) == LOW);
  return a && b;
}

void wifi_connect() {
  WiFi.mode(WIFI_STA);
  WiFi.setSleep(false);
  WiFi.config(ip, gw, mask, dns);
  WiFi.begin(ssid, pass);
  unsigned long t0 = millis();
  while (WiFi.status() != WL_CONNECTED) {
    if (millis() - t0 > 15000) ESP.restart(); // reintento duro si no asocia
    delay(250); Serial.print(".");
  }
  Serial.println();
  Serial.print("WiFi OK: "); Serial.println(WiFi.localIP());
}

void setup() {
  Serial.begin(115200);

  pinMode(PIN_DI1, INPUT_PULLUP);
  pinMode(PIN_DI2, INPUT_PULLUP);
  pinMode(PIN_DI3, INPUT_PULLUP);
  pinMode(PIN_DI4, INPUT_PULLUP);
  analogReadResolution(12);

  wifi_connect();

  // Servidor Modbus TCP
  mb.server();

  // Coils 0..3 (DI1..DI4)
  mb.addCoil(0); mb.addCoil(1); mb.addCoil(2); mb.addCoil(3);

  // Input Registers 0..2 → [Rntc(kΩ×10), TempCx10, ADC]
  mb.addIreg(0);
  mb.addIreg(1);
  mb.addIreg(2);

  // Holding 0 → bitmask DI, 1..3 → espejo de IREG
  mb.addHreg(0, 0);
  mb.addHreg(1, 0);
  mb.addHreg(2, 0);
  mb.addHreg(3, 0);

  Serial.println("MODBUS TCP LISTO en 502");
}

void loop() {
  // Mantener servidor atendido frecuentemente
  mb.task();

  // Auto-reconectar WiFi si cae
  if (WiFi.status() != WL_CONNECTED) {
    wifi_connect();
    mb.server(); // idempotente, asegura socket tras reconexión
  }

  // ── Lectura DI → Coils + bitmask
  bool d1 = readDI(PIN_DI1);
  bool d2 = readDI(PIN_DI2);
  bool d3 = readDI(PIN_DI3);
  bool d4 = readDI(PIN_DI4);

  mb.Coil(0, d1);
  mb.Coil(1, d2);
  mb.Coil(2, d3);
  mb.Coil(3, d4);

  uint16_t mask = (d1?1:0) | ((d2?1:0)<<1) | ((d3?1:0)<<2) | ((d4?1:0)<<3);
  mb.Hreg(0, mask);

  // ── Lectura NTC KY-013 (S–V–G: Señal–3V3–GND)

  int   adc  = readADCavg(PIN_NTC, 8);
  float V    = (adc * VCC) / ADCMX;
  V = constrain(V, 0.05f, VCC - 0.05f);
  
  float Rntc = Rref * V / (VCC - V);

  float invT = (1.0f/T0K) + (1.0f/BETA) * logf(Rntc / R0);
  float Tk   = 1.0f / invT;
  float Tc   = Tk - 273.15f;

  uint16_t R10     = (uint16_t) lroundf((Rntc / 1000.0f) * 10.0f);
  int16_t  Tc_x10  = (int16_t)  lroundf(Tc * 10.0f);

  mb.Ireg(0, R10);
  mb.Ireg(1, (uint16_t) Tc_x10); 
  mb.Ireg(2, (uint16_t) adc);

  // Espejo en Holding (compatibilidad SCADA/PLC)
  mb.Hreg(1, R10);
  mb.Hreg(2, (uint16_t) Tc_x10);
  mb.Hreg(3, (uint16_t) adc);

  // Log cada 1 s (útil para verificar/calibrar)
  static uint32_t tLog = 0;
  if (millis() - tLog > 1000) {
    tLog = millis();
    Serial.printf("DI=%d%d%d%d  R(kΩ×10)=%u  T(°C×10)=%d  ADC=%d  V=%.2f\n",
                  d1,d2,d3,d4, R10, (int)Tc_x10, adc, V);
  }

  vTaskDelay(1);
}
