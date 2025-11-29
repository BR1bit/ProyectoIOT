#include <WiFi.h>
#include <WebServer.h>
#include <ModbusIP_ESP8266.h>  

// ===== WiFi =====
const char* SSID = "RODRIGUEZ_";
const char* PASS = "Renata2350";

// ===== IPs =====
//IPAddress E1_IP(10,36,239,100);     // servidor sensores
//IPAddress E2_IP(10,36,237,47);      // mailer (servidor Modbus)
IPAddress E1_IP(192,168,1,100);       // servidor sensores
IPAddress E2_IP(192,168,1,101);
const uint16_t MODBUS_PORT = 502;
const uint8_t  UNIT = 1;

// ===== Buzzer =====
const int PIN_BUZZ = 25;

// ===== Reglas =====
const float TEMP_HIGH_ON  = 37.0;   // umbral subir
const float TEMP_HIGH_OFF = 35.5;   // umbral bajar (histeresis)

// ===== Modbus (cliente/maestro) =====
ModbusIP mb; // cliente (maestro)

// ===== Web =====
WebServer server(80);

// ===== Estado leído de E1 =====
bool     coils[4]   = {0};
uint16_t hregE1[4]  = {0};
uint16_t ireg1      = 0;

// ===== Estado de alarma =====
bool alarmNow=false, alarmPrev=false;
uint16_t seq=0;

// Debounce simple (3 muestras consecutivas)
uint8_t c0=0,c1=0,c2=0;   // contadores para coils[0..2]
bool    d0=0,d1=0,d2=0;   // estados estables

// Histeresis temperatura
uint8_t hotCnt=0,coolCnt=0;
bool    tempAlarm=false;

// Para API
uint32_t lastAlarmMillis = 0;
uint16_t lastAlarmSeq    = 0;
uint16_t cause_g = 0;
uint16_t mask_g  = 0;
uint16_t masked_g= 0;

// ===== HTML embebido =====
const char HTML_INDEX[] PROGMEM = R"HTML(
<!doctype html>
<html lang="es">
<head>
<meta charset="utf-8"/>
<meta name="viewport" content="width=device-width,initial-scale=1"/>
<title>Panel M1 - Estado Rack</title>
<style>
  body{font-family:system-ui,-apple-system,Segoe UI,Roboto,Ubuntu,Helvetica,Arial,sans-serif;margin:0;background:#0f172a;color:#e2e8f0}
  header{padding:16px 20px;background:#111827;border-bottom:1px solid #334155}
  h1{margin:0;font-size:18px}
  main{padding:20px}
  .card{background:#111827;border:1px solid #334155;border-radius:12px;padding:16px;margin-bottom:16px}
  .row{display:flex;gap:12px;flex-wrap:wrap}
  .kpi{flex:1 1 160px;background:#0b1220;border:1px solid #334155;border-radius:10px;padding:12px}
  .kpi h3{margin:0 0 6px 0;font-size:13px;color:#93c5fd;font-weight:600}
  .kpi .v{font-size:22px;font-weight:700}
  .badge{display:inline-block;padding:3px 8px;border-radius:999px;font-size:12px;border:1px solid #334155}
  .ok{background:#064e3b;color:#d1fae5;border-color:#065f46}
  .warn{background:#7c2d12;color:#ffedd5;border-color:#9a3412}
  table{width:100%;border-collapse:collapse}
  th,td{border-bottom:1px solid #334155;padding:10px;text-align:left}
  .muted{color:#94a3b8}
  footer{padding:14px 20px;border-top:1px solid #334155;color:#94a3b8}
</style>
</head>
<body>
<header><h1>Panel M1 – Estado de Sensores</h1></header>
<main>
  <div class="row">
    <div class="kpi"><h3>Temperatura</h3><div class="v" id="temp">--.- °C</div></div>
    <div class="kpi"><h3>Alarma</h3><div class="v" id="alarm">---</div></div>
    <div class="kpi"><h3>Último disparo</h3><div class="v"><span id="last">—</span></div></div>
    <div class="kpi"><h3>IP M1</h3><div class="v" id="ip">—</div></div>
  </div>

  <div class="card">
    <h3 class="muted">Sensores</h3>
    <table>
      <thead><tr><th>Canal</th><th>Descripción</th><th>Estado</th></tr></thead>
      <tbody id="tbl"></tbody>
    </table>
  </div>

  <div class="card">
    <h3 class="muted">Causa / Máscara</h3>
    <div>CAUSE: <code id="cause">0</code> &nbsp;&nbsp; MASK: <code id="mask">0</code> &nbsp;&nbsp; MASKED: <code id="masked">0</code></div>
  </div>
</main>
<footer>Actualizando cada 2 s…</footer>
<script>
async function refresh(){
  try{
    const r = await fetch('/api/status'); const j = await r.json();
    document.getElementById('temp').textContent = j.tempC.toFixed(1)+' °C';
    const alarmEl = document.getElementById('alarm');
    alarmEl.innerHTML = j.alarmNow ? '<span class="badge warn">ACTIVA</span>' : '<span class="badge ok">Normal</span>';
    document.getElementById('ip').textContent = j.ip;
    document.getElementById('cause').textContent = j.cause;
    document.getElementById('mask').textContent = j.mask;
    document.getElementById('masked').textContent = j.masked;
    document.getElementById('last').textContent = j.lastSeq>0 ? ('#'+j.lastSeq+' hace '+Math.round(j.lastAgo/1000)+' s') : '—';

    const map = [
      {idx:0, name:'Lateral Izquierda'},
      {idx:1, name:'Lateral Derecha'},
      {idx:2, name:'Frontal (cerrada=1)'},
      {idx:3, name:'Alarma General'}
    ];
    const tb = document.getElementById('tbl'); tb.innerHTML='';
    map.forEach((m,i)=>{
      const tr = document.createElement('tr');
      const c0 = document.createElement('td'); c0.textContent = i;
      const c1 = document.createElement('td'); c1.textContent = m.name;
      const c2 = document.createElement('td'); 
      c2.innerHTML = j.coils[i] ? '<span class="badge ok">1</span>' : '<span class="badge warn">0</span>';
      tr.appendChild(c0); tr.appendChild(c1); tr.appendChild(c2);
      tb.appendChild(tr);
    });
  }catch(e){}
}
refresh();
setInterval(refresh,2000);
</script>
</body>
</html>
)HTML";


void wifi_up(){
  WiFi.mode(WIFI_STA);
  WiFi.setSleep(false);
  WiFi.begin(SSID, PASS);       
  while (WiFi.status()!=WL_CONNECTED){
    delay(300);
  }
}

void setup(){
  Serial.begin(115200);
  pinMode(PIN_BUZZ, OUTPUT);
  digitalWrite(PIN_BUZZ, LOW);

  wifi_up();

  // Modbus maestro
  mb.client();

  // ---- Web routes ----
  server.on("/", HTTP_GET, [](){
    server.send_P(200, "text/html; charset=utf-8", HTML_INDEX);
  });

  server.on("/api/status", HTTP_GET, [](){
    int16_t tRawLocal = (int16_t)hregE1[2];
    float   tempCLocal = tRawLocal / 10.0f;

    String json = "{";
    json += "\"ip\":\"" + WiFi.localIP().toString() + "\",";
    json += "\"coils\":[" + String(coils[0]) + "," + String(coils[1]) + "," + String(coils[2]) + "," + String(coils[3]) + "],";
    json += "\"tempC\":" + String(tempCLocal,1) + ",";
    json += "\"cause\":" + String(cause_g) + ",";
    json += "\"mask\":" + String(mask_g) + ",";
    json += "\"masked\":" + String(masked_g) + ",";
    json += "\"alarmNow\":" + String(alarmNow?1:0) + ",";
    json += "\"lastSeq\":" + String(lastAlarmSeq) + ",";
    json += "\"lastAgo\":" + String(millis()-lastAlarmMillis);
    json += "}";

    server.send(200, "application/json", json);
  });

  server.begin();
  Serial.print("HTTP listo en http://");
  Serial.println(WiFi.localIP());
}

void loop(){
  static uint32_t t=0;

  // Atender HTTP siempre
  server.handleClient();

  // Ciclo ~1s para Modbus/lógica
  if (millis()-t<1000){
    mb.task();
    return;
  }
  t=millis();

  // Conectar a E1 y E2 si hace falta
  if (!mb.isConnected(E1_IP)) mb.connect(E1_IP, MODBUS_PORT);
  if (!mb.isConnected(E2_IP)) mb.connect(E2_IP, MODBUS_PORT);
  mb.task();

  // --- Leer E1 ---
  mb.readCoil(E1_IP, 0, coils, 4, nullptr, UNIT);
  mb.readHreg(E1_IP, 0, hregE1, 4, nullptr, UNIT);
  mb.readIreg(E1_IP, 1, &ireg1, 1, nullptr, UNIT);
  mb.task();

  // Debounce digital (3 muestras)
  c0 = coils[0] ? (uint8_t)min((int)c0+1, 3) : 0;
  c1 = coils[1] ? (uint8_t)min((int)c1+1, 3) : 0;
  // Para frontal usamos el invertido, así el debounce es sobre la condición de alarma (0)
  c2 = (!coils[2]) ? (uint8_t)min((int)c2+1, 3) : 0;

  d0 = (c0>=3);                 // lateral izq estable = 1
  d1 = (c1>=3);                 // lateral der estable = 1
  bool frontal_0 = (c2>=3);     // frontal estable en 0 (alarma)

  // Temperatura con histeresis
  int16_t tRaw  = (int16_t)hregE1[2];
  float   tempC = tRaw / 10.0f;
  if (tempC >= TEMP_HIGH_ON)  { hotCnt = (uint8_t)min((int)hotCnt+1,3); coolCnt=0; }
  else if (tempC <= TEMP_HIGH_OFF){ coolCnt = (uint8_t)min((int)coolCnt+1,3); hotCnt=0; }
  if (hotCnt>=3)  tempAlarm = true;
  if (coolCnt>=3) tempAlarm = false;

  // Máscara (bit=1 habilita la causa)
  uint16_t mask = hregE1[0];

  // Construir CAUSE cruda
  uint16_t cause = 0;
  if (d0)        cause |= (1<<0);      // lat izq
  if (d1)        cause |= (1<<1);      // lat der
  if (frontal_0) cause |= (1<<2);      // frontal en 0
  if (tempAlarm) cause |= (1<<3);      // temp alta estable

  // Aplicar máscara: solo alarman los bits habilitados
  uint16_t masked = cause & mask;

  // Guardar para API
  cause_g  = cause;
  mask_g   = mask;
  masked_g = masked;

  alarmNow = (masked != 0);

  // Buzzer mientras haya alarma
  digitalWrite(PIN_BUZZ, alarmNow ? HIGH : LOW);

  // Flanco de alarma (0 -> 1)
  bool alarmEdge = (!alarmPrev && alarmNow);

  // Log útil
  Serial.printf("DI:[%d %d %d %d] d0=%d d1=%d fr0=%d  TEMP=%.1f  CAUSE=%u MASK=%u MASKED=%u  ALARM[%d->%d] EDGE=%d\n",
    coils[0],coils[1],coils[2],coils[3], d0,d1,frontal_0, tempC, cause, mask, masked, alarmPrev, alarmNow, alarmEdge);

  // Disparar solo en evento nuevo
  if (alarmEdge && mb.isConnected(E2_IP)) {
    uint16_t payload[5];
    payload[0] = cause;                // REG_CAUSE 1000
    payload[1] = (uint16_t)tRaw;       // REG_TEMPX10 1001 (signed en destino)
    payload[2] = mask;                 // REG_MASK 1002
    payload[3] = hregE1[3];            // REG_ADC 1003
    payload[4] = ++seq;                // REG_SEQ 1004

    mb.writeHreg(E2_IP, 1000, payload, 5, nullptr, UNIT);
    mb.task();

    uint16_t one = 1;
    mb.writeHreg(E2_IP, 1005, &one, 1, nullptr, UNIT);  // REG_TRIGGER=1 (flanco)
    mb.task();

    // Guardar para panel
    lastAlarmMillis = millis();
    lastAlarmSeq    = seq;
  }

  alarmPrev = alarmNow;
}
