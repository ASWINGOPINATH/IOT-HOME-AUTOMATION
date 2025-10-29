#include <WiFi.h>
#include <WebServer.h>
#include <OneWire.h>
#include <DallasTemperature.h>
#include <ESP32Servo.h>

// ---------------- USER CONFIG ----------------
const char* WIFI_SSID = "";
const char* WIFI_PASS = "";
const char* ALERT_PHONE = ""; // include country code

// GSM serial pins (Hardware Serial2)
const int GSM_RX_PIN = 16; // to module TX
const int GSM_TX_PIN = 17; // to module RX
const int GSM_BAUD = 9600;
// ---------------------------------------------

// ---------------- PIN DEFINITIONS -------------
const int PIN_LDR       = 34; // ADC
const int PIN_MQ2       = 35; // ADC
const int PIN_PIR       = 23; // digital input
const int PIN_DS18B20   = 15; // oneWire
const int PIN_TRIG      = 12; // ultrasonic trigger
const int PIN_ECHO      = 13; // ultrasonic echo
const int PIN_SERVO     =  4;  // servo PWM
const int PIN_BUZZER    = 19; // buzzer (active HIGH)
const int RELAY_LIGHT   =  2; // relay control (active LOW)
const int RELAY_FAN     = 18; // relay control (active LOW)
// ---------------------------------------------

// ---------------- THRESHOLDS & TIMERS ----------
const int LDR_DARK_THRESHOLD = 800;     // calibrate to your LDR
const float TEMP_FAN_ON      = 30.0;    // Celsius to turn fan on
const float TEMP_FAN_OFF     = 28.0;    // Hysteresis
const int MQ2_THRESHOLD      = 400;     // analog threshold (0-4095)
const int CAR_DISTANCE_CM    = 50;      // distance threshold to open garage
const unsigned long SENSOR_INTERVAL_MS = 1500; // sensor update interval
const unsigned long SMS_COOLDOWN_MS    = 5UL * 60UL * 1000UL; // 5 minutes between SMS
// ---------------------------------------------

// ---------------- GLOBAL OBJECTS ----------------
OneWire oneWire(PIN_DS18B20);
DallasTemperature sensors(&oneWire);
Servo garageServo;
WebServer server(80);
HardwareSerial GSM(2); // Serial2 for GSM
// -----------------------------------------------

// ---------------- STATE VARIABLES ----------------
volatile int ldrVal = 0;
volatile int mq2Val = 0;
volatile float tempC = 0.0;
volatile int distanceCM = 999;
volatile bool motionDetected = false;

bool lightState = false;   // user ON/OFF (when manual)
bool lightAuto  = true;    // auto mode (true = auto)
bool fanState   = false;
bool fanAuto    = true;
bool garageState = false;  // true = open
bool garageAuto  = true;
bool buzzerManualState = false;

unsigned long lastSensorMillis = 0;
unsigned long lastSmsMillis = 0;
// -------------------------------------------------

// ---------- HELPER: Relay active LOW ----------
inline void relayWrite(int pin, bool on) {
  // Our relays are active LOW: LOW -> relay ON, HIGH -> relay OFF
  digitalWrite(pin, on ? LOW : HIGH);
}
// ------------------------------------------------

// ---------- Ultrasonic distance (cm) ----------
long measureDistanceCM() {
  digitalWrite(PIN_TRIG, LOW);
  delayMicroseconds(2);
  digitalWrite(PIN_TRIG, HIGH);
  delayMicroseconds(10);
  digitalWrite(PIN_TRIG, LOW);
  long duration = pulseIn(PIN_ECHO, HIGH, 30000); // timeout 30ms
  if (duration == 0) return 999;
  return (long)(duration / 58.0);
}
// ------------------------------------------------

// ---------- Send SMS via GSM (basic) ----------
void sendSMS(const char* message) {
  unsigned long now = millis();
  if (now - lastSmsMillis < SMS_COOLDOWN_MS) {
    Serial.println("[SMS] Cooldown active - not sending");
    return;
  }
  Serial.println("[SMS] Sending: ");
  Serial.println(message);
  GSM.println("AT");
  delay(200);
  GSM.println("AT+CMGF=1"); // text mode
  delay(200);
  GSM.print("AT+CMGS=\"");
  GSM.print(ALERT_PHONE);
  GSM.println("\"");
  delay(200);
  GSM.print(message);
  delay(200);
  GSM.write(26); // Ctrl+Z
  delay(3000);
  lastSmsMillis = now;
}
// ------------------------------------------------

// ---------------- Web UI HTML -----------------
String webPage() {
  const char* html = R"rawliteral(
<!doctype html>
<html>
<head>
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>ESP32 Home Dashboard</title>
<style>
  :root{--bg:#f5f6f8;--card:#ffffff;--text:#111;--muted:#6b7280;--accent:#0ea5a4;}
  body{margin:0;font-family:Inter,system-ui,-apple-system,Segoe UI,Roboto,'Helvetica Neue',Arial;background:var(--bg);color:var(--text);}
  header{padding:18px 16px;text-align:center;}
  h1{margin:0;font-size:18px;}
  .grid{display:grid;grid-template-columns:repeat(auto-fit,minmax(240px,1fr));gap:14px;padding:12px;}
  .card{background:var(--card);border-radius:12px;padding:14px;box-shadow:0 1px 4px rgba(16,24,40,0.04);display:flex;flex-direction:column;align-items:center;}
  .title{font-size:14px;margin-bottom:8px;color:var(--muted);}
  .donut{width:94px;height:94px;border-radius:50%;background:conic-gradient(var(--accent) 0deg,#e6eef0 0deg);display:flex;align-items:center;justify-content:center;margin:6px 0;position:relative;}
  .donut .val{font-weight:600;}
  .controls{display:flex;gap:8px;flex-wrap:wrap;justify-content:center;margin-top:8px;}
  .btn{border:0;padding:8px 10px;border-radius:10px;font-weight:600;cursor:pointer;min-width:88px;}
  .btn.on{background:#10b981;color:#fff;} /* ON style */
  .btn.off{background:#ef4444;color:#fff;} /* OFF style */
  .btn.auto{background:#3b82f6;color:#fff;} /* AUTO */
  .btn.manual{background:#9ca3af;color:#fff;} /* MANUAL */
  .small{font-size:13px;color:var(--muted);margin-top:6px;}
  footer{text-align:center;padding:8px;font-size:12px;color:var(--muted);}
</style>
</head>
<body>
<header><h1>ESP32 • Smart Home</h1></header>
<main class="grid">
  <section class="card">
    <div class="title">Light (LDR)</div>
    <div id="ldrDonut" class="donut" style="--p:0deg"><div class="val" id="ldrVal">0</div></div>
    <div class="controls">
      <button id="lightToggle" class="btn off">OFF</button>
      <button id="lightMode" class="btn auto">AUTO</button>
    </div>
    <div class="small">12V relay (active LOW)</div>
  </section>
  <section class="card">
    <div class="title">Fan (Temp)</div>
    <div id="tempDonut" class="donut" style="--p:0deg"><div class="val" id="tempVal">0°C</div></div>
    <div class="controls">
      <button id="fanToggle" class="btn off">OFF</button>
      <button id="fanMode" class="btn auto">AUTO</button>
    </div>
    <div class="small">12V relay (active LOW) • Hysteresis control</div>
  </section>
  <section class="card">
    <div class="title">Garage (Distance)</div>
    <div id="distDonut" class="donut" style="--p:0deg"><div class="val" id="distVal">0cm</div></div>
    <div class="controls">
      <button id="garageToggle" class="btn off">CLOSED</button>
      <button id="garageMode" class="btn auto">AUTO</button>
    </div>
    <div class="small">Servo controlled (0° closed, 90° open)</div>
  </section>
  <section class="card">
    <div class="title">Gas / Flame (MQ-2)</div>
    <div id="mq2Donut" class="donut" style="--p:0deg"><div class="val" id="mq2Val">0</div></div>
    <div class="controls">
      <button id="buzzerToggle" class="btn off">BUZZER OFF</button>
    </div>
    <div class="small">Triggers buzzer + SMS on threshold</div>
  </section>
  <section class="card">
    <div class="title">Motion (PIR)</div>
    <div style="font-size:22px;font-weight:700;margin:12px 0;" id="motionText">No Motion</div>
    <div class="small">Motion triggers buzzer + SMS</div>
  </section>
</main>
<footer>Auto-refresh every 2s • Donut shows normalized values</footer>

<script>
async function updateDashboard(){
  try{
    const res = await fetch('/data');
    const j = await res.json();
    function setDonut(id, value, max, label){
      const deg = Math.min(360, Math.round((value / max) * 360));
      document.getElementById(id).style.setProperty('--p', deg + 'deg');
      document.getElementById(label).innerText = (label==='tempVal'? value.toFixed(1) + '°C' : (label==='distVal'? value + 'cm' : value));
    }
    setDonut('ldrDonut', j.ldr, 4095, 'ldrVal');
    setDonut('tempDonut', j.temp, 60, 'tempVal');
    setDonut('mq2Donut', j.mq2, 4095, 'mq2Val');
    setDonut('distDonut', j.dist, 300, 'distVal');
    document.getElementById('motionText').innerText = j.motion ? '⚠ Motion Detected' : 'No Motion';
    setBtn('lightToggle', j.light, ['ON','OFF']);
    setBtn('fanToggle', j.fan, ['ON','OFF']);
    setBtn('garageToggle', j.garage, ['OPEN','CLOSED'], true);
    setBtn('buzzerToggle', j.buzzer, ['ON','OFF'], false, true);
    setMode('lightMode', j.lightAuto);
    setMode('fanMode', j.fanAuto);
    setMode('garageMode', j.garageAuto);
  }catch(e){ console.error('Update failed', e); }
}

function setBtn(id, state, labels=['ON','OFF'], invert=false, buzzer=false){
  const el = document.getElementById(id);
  const on = !!state;
  if(on){ el.className = 'btn on'; el.innerText = buzzer ? 'BUZZER ON' : (invert ? labels[1] : labels[0]); }
  else { el.className = 'btn off'; el.innerText = buzzer ? 'BUZZER OFF' : (invert ? labels[0] : labels[1]); }
}

function setMode(id, isAuto){
  const el = document.getElementById(id);
  if(isAuto){ el.className = 'btn auto'; el.innerText = 'AUTO'; }
  else { el.className = 'btn manual'; el.innerText = 'MANUAL'; }
}

document.getElementById('lightToggle').onclick = ()=>fetch('/toggle?d=light');
document.getElementById('fanToggle').onclick = ()=>fetch('/toggle?d=fan');
document.getElementById('garageToggle').onclick = ()=>fetch('/toggle?d=garage');
document.getElementById('buzzerToggle').onclick = ()=>fetch('/toggle?d=buzzer');

document.getElementById('lightMode').onclick = ()=>fetch('/toggle?d=lightAuto');
document.getElementById('fanMode').onclick = ()=>fetch('/toggle?d=fanAuto');
document.getElementById('garageMode').onclick = ()=>fetch('/toggle?d=garageAuto');

updateDashboard();
setInterval(updateDashboard, 2000);
</script>
</body>
</html>
)rawliteral";
  return String(html);
}
// -------------------------------------------------

// ---------------- Web endpoints ----------------
void handleRoot(){ server.send(200, "text/html", webPage()); }

void handleData(){
  String json = "{";
  json += "\"ldr\":" + String(ldrVal) + ",";
  json += "\"temp\":" + String(tempC,1) + ",";
  json += "\"mq2\":" + String(mq2Val) + ",";
  json += "\"dist\":" + String(distanceCM) + ",";
  json += "\"motion\":" + String(motionDetected ? "true" : "false") + ",";
  json += "\"light\":" + String(lightState ? "true" : "false") + ",";
  json += "\"fan\":" + String(fanState ? "true" : "false") + ",";
  json += "\"garage\":" + String(garageState ? "true" : "false") + ",";
  json += "\"buzzer\":" + String(digitalRead(PIN_BUZZER) ? "true" : "false") + ",";
  json += "\"lightAuto\":" + String(lightAuto ? "true" : "false") + ",";
  json += "\"fanAuto\":" + String(fanAuto ? "true" : "false") + ",";
  json += "\"garageAuto\":" + String(garageAuto ? "true" : "false");
  json += "}";
  server.send(200, "application/json", json);
}

void handleToggle(){
  if(!server.hasArg("d")) { server.send(400, "text/plain", "missing arg"); return; }
  String d = server.arg("d");
  if(d == "light"){ lightState = !lightState; lightAuto = false; }
  else if(d == "fan"){ fanState = !fanState; fanAuto = false; }
  else if(d == "garage"){ garageState = !garageState; garageAuto = false; garageServo.write(garageState ? 90 : 0); }
  else if(d == "buzzer"){ buzzerManualState = !buzzerManualState; digitalWrite(PIN_BUZZER, buzzerManualState ? HIGH : LOW); }
  else if(d == "lightAuto"){ lightAuto = !lightAuto; }
  else if(d == "fanAuto"){ fanAuto = !fanAuto; }
  else if(d == "garageAuto"){ garageAuto = !garageAuto; }
  server.send(200, "text/plain", "ok");
}
// -------------------------------------------------

void setup() {
  Serial.begin(115200);
  delay(100);

  // Pins & peripherals
  pinMode(PIN_LDR, INPUT);
  pinMode(PIN_MQ2, INPUT);
  pinMode(PIN_PIR, INPUT);
  pinMode(PIN_TRIG, OUTPUT);
  pinMode(PIN_ECHO, INPUT);
  pinMode(PIN_BUZZER, OUTPUT);
  pinMode(RELAY_LIGHT, OUTPUT);
  pinMode(RELAY_FAN, OUTPUT);

  // initialize outputs
  relayWrite(RELAY_LIGHT, false);
  relayWrite(RELAY_FAN, false);
  digitalWrite(PIN_BUZZER, LOW);

  // sensors & servo
  sensors.begin();
  garageServo.attach(PIN_SERVO);
  garageServo.write(0);

  // GSM serial
  GSM.begin(GSM_BAUD, SERIAL_8N1, GSM_RX_PIN, GSM_TX_PIN);
  delay(200);

  // WiFi
  WiFi.mode(WIFI_STA);
  WiFi.begin(WIFI_SSID, WIFI_PASS);
  Serial.print("[WiFi] Connecting");
  unsigned long start = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - start < 20000) {
    delay(300);
    Serial.print(".");
  }
  if (WiFi.status() == WL_CONNECTED) {
    Serial.println("\n[WiFi] Connected: " + WiFi.localIP().toString());
  } else {
    Serial.println("\n[WiFi] Failed, starting AP 'ESP32_Home'");
    WiFi.softAP("ESP32_Home");
    Serial.println("AP IP: " + WiFi.softAPIP().toString());
  }

  // Web server routes
  server.on("/", handleRoot);
  server.on("/data", handleData);
  server.on("/toggle", handleToggle);
  server.begin();
  Serial.println("[HTTP] Server started");
}

// ---------------- main loop ----------------
void loop() {
  server.handleClient();

  unsigned long now = millis();
  if (now - lastSensorMillis >= SENSOR_INTERVAL_MS) {
    lastSensorMillis = now;

    // read sensors
    ldrVal = analogRead(PIN_LDR);
    mq2Val = analogRead(PIN_MQ2);
    sensors.requestTemperatures();
    tempC = sensors.getTempCByIndex(0);
    motionDetected = (digitalRead(PIN_PIR) == HIGH);
    distanceCM = (int)measureDistanceCM();

    // Auto logic: LIGHT (fixed)
if (lightAuto) {
  // Turn ON when it's dark (LDR reading is LOW)
  lightState = (ldrVal <= LDR_DARK_THRESHOLD);
  relayWrite(RELAY_LIGHT, lightState);
} else {
  relayWrite(RELAY_LIGHT, lightState);
}

    // Fan auto with hysteresis
    if (fanAuto) {
      if (tempC >= TEMP_FAN_ON) fanState = false;
      else if (tempC <= TEMP_FAN_OFF) fanState = true;
      relayWrite(RELAY_FAN, fanState);
    } else relayWrite(RELAY_FAN, fanState);

    // Garage auto
    if (garageAuto) {
      garageState = (distanceCM <= CAR_DISTANCE_CM);
      garageServo.write(garageState ? 90 : 0);
    }

    // Buzzer alerts
    if (motionDetected || mq2Val >= MQ2_THRESHOLD) {
      digitalWrite(PIN_BUZZER, HIGH);
      if (motionDetected) sendSMS("⚠ Motion detected at home!");
      if (mq2Val >= MQ2_THRESHOLD) sendSMS("⚠ Gas / Flame alert!");
    } else {
      if (!buzzerManualState) digitalWrite(PIN_BUZZER, LOW);
    }
  }
}
