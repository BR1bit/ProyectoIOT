

// ====== E2Esclavo.ino (con NTP + diagnóstico SMTP + fallback + backoff) ======
#include <WiFi.h>
#include "esp_wifi.h"
#include <ModbusIP_ESP8266.h>
#include <ESP_Mail_Client.h>
#include <time.h>
#include <LittleFS.h>
#include <FS.h>    

// ===== WiFi =====
#define WIFI_SSID  "RODRIGUEZ_"
#define WIFI_PASS  "Renata2350"  

// IP estática (ajustadas según tu red)
const IPAddress MY_IP (192, 168, 1, 101);
const IPAddress MY_GW (192, 168, 1,  1);
const IPAddress MY_MK (255,255,255,  0);
const IPAddress MY_DNS(8,   8,  8,   8);

// ===== SMTP (Gmail) =====
#define SMTP_HOST  "smtp.gmail.com"
// Usaremos fallback: primero 587 (STARTTLS) y si falla, 465 (SSL)
#define SMTP_LOGIN "brodriguez135@gmail.com"
#define SMTP_PASS  "hagu vprc fexp apef"    // ⚠️ CAMBIA ESTO por tu App Password
// NOTA: Usa la App Password que ya sabes que es correcta.

#define MAIL_FROM  "brodriguez135@gmail.com"
#define MAIL_TO    "brunorodriguez@apes.edu.uy" // Correo de destino

// ===== Registros Modbus =====
const uint16_t REG_CAUSE   = 1000; // bitfield: 0=lat izq,1=lat der,2=frontal_0,3=temp>36
const uint16_t REG_TEMPX10 = 1001; // int16
const uint16_t REG_MASK    = 1002;
const uint16_t REG_ADC     = 1003;
const uint16_t REG_SEQ     = 1004; // contador de evento desde M
const uint16_t REG_TRIGGER = 1005; // 1 = disparar
const uint16_t REG_STATUS  = 1010; // 0 idle, 1 sending, 2 OK, 3 FAIL

// ===== Globals =====
ModbusIP mb;          // servidor Modbus TCP
SMTPSession smtp;

static volatile bool wifiConnecting = false;
static volatile bool wifiGotIp      = false;

static uint16_t lastSeq   = 0xFFFF;   
static uint16_t lastTrig  = 0;        // para flanco 0->1
static uint32_t lastTryMs = 0;

static uint32_t nextMailTryMs = 0;    // backoff para reintentos
static uint32_t backoffMs     = 5000; // 5s inicial
const  uint32_t backoffMaxMs  = 300000; // 5 min

// ===== Zona horaria (Montevideo, UTC-3, sin DST) + NTP =====
static const long  TZ_GMT_OFFSET = -3 * 3600;
static const int   TZ_DAYLIGHT   = 0;

bool syncTime(uint32_t timeout_ms = 8000) {
  configTime(TZ_GMT_OFFSET, TZ_DAYLIGHT, "pool.ntp.org", "time.google.com");
  uint32_t t0 = millis();
  time_t now; struct tm info;
  do {
    delay(200);
    time(&now);
    localtime_r(&now, &info);
    if (info.tm_year >= (2020 - 1900)) {
      Serial.printf("[NTP] OK: %02d-%02d-%04d %02d:%02d:%02d\n",
        info.tm_mday, info.tm_mon+1, info.tm_year+1900, info.tm_hour, info.tm_min, info.tm_sec);
      return true;
    }
  } while (millis() - t0 < timeout_ms);
  Serial.println("[NTP] TIMEOUT: no se pudo sincronizar hora");
  return false;
}

// ===== Utilidades de red =====
bool canTcp(IPAddress ip, uint16_t port, uint32_t ms=2000) {
  WiFiClient c; bool ok = c.connect(ip, port, ms); if (ok) c.stop(); return ok;
}
bool canTcpHost(const char* host, uint16_t port, uint32_t ms=2000) {
  IPAddress ip;
  if (WiFi.hostByName(host, ip) != 1) { Serial.printf("[NET] No resuelve %s\n", host); return false; }
  bool ok = canTcp(ip, port, ms);

  return ok;
}

// Multi-probe de “Internet útil”
bool haveInternet(uint32_t ms=2500) {
  if (canTcp(IPAddress(1,1,1,1), 443, ms)) return true; // HTTPS sin DNS
  if (canTcp(IPAddress(8,8,8,8),  53, ms)) return true; // DNS TCP sin DNS propio
  // HTTP 204 (detecta portales/redirect)
  WiFiClient client;
  if (client.connect("clients3.google.com", 80, ms)) {
    client.printf("GET /generate_204 HTTP/1.1\r\nHost: clients3.google.com\r\nConnection: close\r\n\r\n");
    uint32_t t0 = millis();
    while (client.connected() && millis()-t0 < ms) {
      String line = client.readStringUntil('\n');
      if (line.startsWith("HTTP/1.1 204")) { client.stop(); return true; }
      if (line.startsWith("HTTP/1.1 30"))  { client.stop(); return false; } // portal/redirect
    }
    client.stop();
  }
  return false;
}

// ===== Eventos WiFi =====
void onWiFiEvent(WiFiEvent_t event) {
  switch (event) {
    case ARDUINO_EVENT_WIFI_STA_START:
      Serial.println("[WiFi] STA_START");
      break;
    case ARDUINO_EVENT_WIFI_STA_CONNECTED:
      Serial.println("[WiFi] STA_CONNECTED (asociado al AP)");
      break;
    case ARDUINO_EVENT_WIFI_STA_DISCONNECTED:
      Serial.println("[WiFi] STA_DISCONNECTED");
      wifiConnecting = false;
      wifiGotIp = false;
      break;
    case ARDUINO_EVENT_WIFI_STA_GOT_IP:
      Serial.printf("[WiFi] GOT_IP -> %s (RSSI=%d, CH=%d, BSSID=%s)\n",
                    WiFi.localIP().toString().c_str(), WiFi.RSSI(),
                    WiFi.channel(), WiFi.BSSIDstr().c_str());
      wifiGotIp = true;
      wifiConnecting = false;
      break;
    default:
      break;
  }
}

// ===== Conectar WiFi (IP estática + timeout) =====
void wifi_up() {
  if (wifiConnecting || WiFi.status() == WL_CONNECTED) return;

  Serial.println("\n[WiFi] Init...");
  wifiConnecting = true;
  wifiGotIp = false;

  // Limpieza del estado previo
  WiFi.persistent(false);
  WiFi.disconnect(true, true);
  delay(200);
  esp_wifi_stop();
  delay(100);
  esp_wifi_start();

  WiFi.mode(WIFI_STA);
  WiFi.setSleep(false);
  WiFi.setHostname("rack-e2");

  // IP estática
  WiFi.config(MY_IP, MY_GW, MY_MK, MY_DNS);

  // Red abierta o WPA2-PSK
  if (strlen(WIFI_PASS) == 0) WiFi.begin(WIFI_SSID);
  else                         WiFi.begin(WIFI_SSID, WIFI_PASS);

  unsigned long t0 = millis();
  const unsigned long TIMEOUT = 20000; // 20 s
  while (!wifiGotIp && (millis() - t0) < TIMEOUT) {
    Serial.print('.');
    delay(300);
  }
  Serial.println();

  if (!wifiGotIp) {
    Serial.printf("[WiFi] TIMEOUT. status=%d  IP=%s\n",
                  WiFi.status(), WiFi.localIP().toString().c_str());
    wifiConnecting = false;
  }
}

bool prepareSmtpSession(ESP_Mail_Session *session, uint16_t port, bool startTLS) {
  // Configuración de la sesión
  session->server.host_name = SMTP_HOST;
  session->server.port      = port;
  session->login.email      = SMTP_LOGIN;
  session->login.password   = SMTP_PASS;
  session->secure.startTLS  = startTLS;
  return true;
}


// ===== Envío de correo
bool sendEmail(uint16_t cause, int16_t tempX10, uint16_t mask, uint16_t adc, uint16_t seq) {
  
  // Crear el mensaje
  SMTP_Message msg;
  msg.sender.name  = "Rack Mailer E2";
  msg.sender.email = MAIL_FROM;
  msg.subject      = "ALERTA Rack (E2) seq=" + String(seq);

  bool lat_izq = cause & (1 << 0);
  bool lat_der = cause & (1 << 1);
  bool fr0     = cause & (1 << 2);
  bool thot    = cause & (1 << 3);
  float tempC  = ((int16_t)tempX10) / 10.0f;

  String body =
    "Se recibió TRIGGER de alarma desde M.\n\n"
    "Detalle:\n"
    "  CAUSE bits: " + String(cause) + "  (izq=" + String(lat_izq) + ", der=" + String(lat_der) +
    ", frontal_0=" + String(fr0) + ", temp>36=" + String(thot) + ")\n"
    "  Temp: " + String(tempC, 1) + " °C  (x10=" + String(tempX10) + ")\n"
    "  MASK: " + String(mask) + "\n"
    "  ADC:  " + String(adc) + "\n"
    "  SEQ:  " + String(seq) + "\n";

  msg.addRecipient("Alertas", MAIL_TO);
  msg.text.content = body.c_str();

  // Intentar 587 
  ESP_Mail_Session session;
  uint32_t t0 = millis();
  bool ok = false;

  // Intento 587 STARTTLS
  if (canTcpHost(SMTP_HOST, 587)) {
    Serial.println("[SMTP] Intentando 587 STARTTLS...");
    prepareSmtpSession(&session, 587, true);
    
    if (smtp.connect(&session)) { // Intentar conectar
        ok = MailClient.sendMail(&smtp, &msg, true); // Enviar y cerrar la sesión
    } else {
        Serial.printf("[SMTP] 587 CONNECT FAIL: %s (code=%d)\n", smtp.errorReason().c_str(), smtp.statusCode());
    }
    smtp.closeSession();
  }

  // Intento 465 SSL directo (solo si el intento 1 falló)
  if (!ok && canTcpHost(SMTP_HOST, 465)) {
    Serial.println("[SMTP] Intentando 465 SSL...");
    prepareSmtpSession(&session, 465, false);
    
    if (smtp.connect(&session)) { // Intentar conectar
        ok = MailClient.sendMail(&smtp, &msg, true); // Enviar y cerrar la sesión
    } else {
        Serial.printf("[SMTP] 465 CONNECT FAIL: %s (code=%d)\n", smtp.errorReason().c_str(), smtp.statusCode());
    }
    smtp.closeSession();
  }
  
  Serial.printf("[MAIL] %s en %lu ms\n", ok ? "OK" : "FAIL", millis()-t0);
  return ok;
}

void setup() {
  Serial.begin(115200);
  
  delay(200);
  Serial.println("[BOOT] E2Esclavo arrancando...");
  
  // === Montar y verificar LittleFS ===
  Serial.println("[FS] Montando LittleFS...");
  if (!LittleFS.begin(true)) {    // true => auto-format si falla
    Serial.println("[FS] ERROR: no se pudo montar/formatear LittleFS");
  } else {
    Serial.println("[FS] LittleFS OK");
  }


  WiFi.onEvent(onWiFiEvent);
  wifi_up();

  // Activar depuración SMTP globalmente
  smtp.debug(1); 
  
  // NTP antes de TLS
  syncTime();

  // Servidor Modbus
  mb.server();
  // Exponer registros
  mb.addHreg(REG_CAUSE,   0);
  mb.addHreg(REG_TEMPX10, 0);
  mb.addHreg(REG_MASK,    0);
  mb.addHreg(REG_ADC,     0);
  mb.addHreg(REG_SEQ,     0);
  mb.addHreg(REG_TRIGGER, 0);
  mb.addHreg(REG_STATUS,  0);

  lastSeq  = 0xFFFF; // primer evento siempre entra
  lastTrig = 0;
}

void loop() {
  mb.task();

  // Reintento WiFi cada 15 s si no tenemos IP (y reabrir socket)
  if (!wifiGotIp && !wifiConnecting && (millis() - lastTryMs > 15000)) {
    lastTryMs = millis();
    wifi_up();
    if (wifiGotIp) mb.server();
  }

  // Leer disparadores
  uint16_t trig = mb.Hreg(REG_TRIGGER);
  uint16_t seq  = mb.Hreg(REG_SEQ);

  // Log de cambios
  static uint16_t prevTrig = 0, prevSeq = 0xFFFF;
  if (trig != prevTrig || seq != prevSeq) {
    Serial.printf("[MODBUS] TRIGGER=%u SEQ=%u (lastSeq=%u, lastTrig=%u)\n", trig, seq, lastSeq, lastTrig);
    prevTrig = trig; prevSeq = seq;
  }

  // Disparar si: TRIGGER=1 y (flanco 0->1) o (cambió SEQ)
  bool trigEdge = (trig == 1 && lastTrig == 0);
  bool newSeq   = (seq != lastSeq);

  if (trig == 1 && (trigEdge || newSeq)) {
    // Backoff: no reintentes antes de tiempo
    if (millis() < nextMailTryMs) {
      lastTrig = trig; // actualizar flanco local
      return;
    }

    mb.Hreg(REG_STATUS, 1); // sending

    uint16_t cause = mb.Hreg(REG_CAUSE);
    int16_t  tX10  = (int16_t)mb.Hreg(REG_TEMPX10);
    uint16_t mask  = mb.Hreg(REG_MASK);
    uint16_t adc   = mb.Hreg(REG_ADC);

    bool ok = false;

    if (wifiGotIp && haveInternet()) {
      // Check puertos SMTP + fallback y envío
      if (!canTcpHost(SMTP_HOST, 587) && !canTcpHost(SMTP_HOST, 465)) {
        Serial.println("[MAIL] Bloqueo SMTP (587/465).");
        ok = false;
      } else {
        ok = sendEmail(cause, tX10, mask, adc, seq);
      }
    } else {
      Serial.println("[MAIL] Sin salida útil (Internet/portal).");
    }

    mb.Hreg(REG_STATUS, ok ? 2 : 3);

    if (ok) {
      // Handshake: limpiar SOLO si se envió OK
      mb.Hreg(REG_TRIGGER, 0);
      lastSeq = seq;
      lastTrig = 0;
      backoffMs = 5000; // reset backoff para el próximo evento
    } else {
      // Mantener TRIGGER=1 y lastSeq sin cambiar -> reintentaremos luego
      backoffMs = min<uint32_t>(backoffMs * 2, backoffMaxMs);
    }
    nextMailTryMs = millis() + backoffMs;
  }

  // Actualizar flanco local
  lastTrig = trig;
}
