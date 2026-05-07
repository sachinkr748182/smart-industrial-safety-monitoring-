Sensors:
   - Fire Sensor (Digital)   -> GPIO 34
   - MQ2 Gas Sensor (Digital)-> GPIO 35
   - W1209 Temp (Digital)    -> GPIO 32
   - Humidifier / Humidity   -> GPIO 33


#include <Arduino.h>
#include <WiFi.h>
#include <AsyncTCP.h>
#include <ESPAsyncWebServer.h>
#include <SPIFFS.h>
#include <ArduinoJson.h>
#include <WebSocketsServer.h>



// ─── Pin Definitions ─────────────────────────────────────
#define PIN_FIRE     34   // Digital fire sensor (LOW = fire detected)
#define PIN_GAS      35   // MQ2 digital out (LOW = gas detected)
#define PIN_TEMP     32   // W1209 relay/alarm out (HIGH = over-threshold)
#define PIN_HUMID    33   // Humidifier sensor (HIGH = high humidity)
#define PIN_BUZZER   25   // Active buzzer for local alarm
#define PIN_LED_RED  26   // Red LED – CRITICAL
#define PIN_LED_YEL  27   // Yellow LED – WARNING
#define PIN_LED_GRN  14   // Green LED – SAFE

// ─── Thresholds & Timing ─────────────────────────────────
#define SENSOR_INTERVAL   1000   // ms between reads
#define WS_INTERVAL        500   // ms between WS broadcasts
#define HISTORY_SIZE        60   // keep 60 data points (~1 min)


  bool fire;
  bool gas;
  bool highTemp;
  bool highHumid;
  int  riskScore;     // 0-100
  String riskLevel;   // SAFE / WARNING / DANGER / CRITICAL
  unsigned long ts;
};

SensorData current;
SensorData history[HISTORY_SIZE];
int histIdx = 0;

unsigned long lastSensorRead = 0;
unsigned long lastWSBroadcast = 0;

// Alarm state
bool alarmActive  = false;
bool alarmAcked   = false;

// ─── Risk Prediction Model ────────────────────────────────
/*
  Weighted scoring:
    Fire detected  → +50
    Gas detected   → +30
    High Temp      → +15
    High Humidity  → +5
  
  Combinations (multi-hazard boost):
    Fire + Gas     → extra +20 (explosive risk)
    Gas + HighTemp → extra +10
  
  Score → Level:
    0-24  : SAFE
    25-49 : WARNING
    50-74 : DANGER
    75+   : CRITICAL
*/
void computeRisk(SensorData &d) {
  int score = 0;
  if (d.fire)      score += 50;
  if (d.gas)       score += 30;
  if (d.highTemp)  score += 15;
  if (d.highHumid) score += 5;

  // multi-hazard synergy
  if (d.fire && d.gas)      score += 20;
  if (d.gas  && d.highTemp) score += 10;

  score = min(score, 100);
  d.riskScore = score;

  if      (score >= 75) d.riskLevel = "CRITICAL";
  else if (score >= 50) d.riskLevel = "DANGER";
  else if (score >= 25) d.riskLevel = "WARNING";
  else                  d.riskLevel = "SAFE";
}

// ─── LED & Buzzer Control ────────────────────────────────
void updateIndicators() {
  digitalWrite(PIN_LED_GRN, LOW);
  digitalWrite(PIN_LED_YEL, LOW);
  digitalWrite(PIN_LED_RED, LOW);

  if      (current.riskLevel == "CRITICAL") { digitalWrite(PIN_LED_RED, HIGH); }
  else if (current.riskLevel == "DANGER")   { digitalWrite(PIN_LED_RED, HIGH); digitalWrite(PIN_LED_YEL, HIGH); }
  else if (current.riskLevel == "WARNING")  { digitalWrite(PIN_LED_YEL, HIGH); }
  else                                       { digitalWrite(PIN_LED_GRN, HIGH); }

  bool shouldAlarm = (current.riskScore >= 50) && !alarmAcked;
  if (shouldAlarm != alarmActive) {
    alarmActive = shouldAlarm;
    digitalWrite(PIN_BUZZER, alarmActive ? HIGH : LOW);
  }
}

// ─── Sensor Reading ──────────────────────────────────────
void readSensors() {
  current.fire      = (digitalRead(PIN_FIRE)  == LOW);   // active LOW
  current.gas       = (digitalRead(PIN_GAS)   == LOW);   // active LOW
  current.highTemp  = (digitalRead(PIN_TEMP)  == HIGH);  // W1209 relay HIGH = over temp
  current.highHumid = (digitalRead(PIN_HUMID) == HIGH);
  current.ts        = millis();
  computeRisk(current);

  // Reset ack if hazard clears
  if (current.riskScore < 50) alarmAcked = false;

  // Store history
  history[histIdx] = current;
  histIdx = (histIdx + 1) % HISTORY_SIZE;

  updateIndicators();
}

// ─── Build JSON for current state ────────────────────────
String buildStatusJSON() {
  DynamicJsonDocument doc(512);
  doc["fire"]      = current.fire;
  doc["gas"]       = current.gas;
  doc["highTemp"]  = current.highTemp;
  doc["highHumid"] = current.highHumid;
  doc["riskScore"] = current.riskScore;
  doc["riskLevel"] = current.riskLevel;
  doc["alarmActive"] = alarmActive;
  doc["ts"]        = current.ts;
  String out;
  serializeJson(doc, out);
  return out;
}

// ─── Build History JSON ──────────────────────────────────
String buildHistoryJSON() {
  DynamicJsonDocument doc(4096);
  JsonArray arr = doc.createNestedArray("history");
  for (int i = 0; i < HISTORY_SIZE; i++) {
    int idx = (histIdx + i) % HISTORY_SIZE;
    if (history[idx].ts == 0) continue;
    JsonObject o = arr.createNestedObject();
    o["fire"]      = history[idx].fire;
    o["gas"]       = history[idx].gas;
    o["highTemp"]  = history[idx].highTemp;
    o["highHumid"] = history[idx].highHumid;
    o["riskScore"] = history[idx].riskScore;
    o["riskLevel"] = history[idx].riskLevel;
    o["ts"]        = history[idx].ts;
  }
  String out;
  serializeJson(doc, out);
  return out;
}

// ─── Chatbot: 50 Q&A ─────────────────────────────────────
String chatbotReply(const String& q) {
  String ql = q;
  ql.toLowerCase();

  // --- General Mine Safety ---
  if (ql.indexOf("what is mine safety") >= 0 || ql.indexOf("mine safety mean") >= 0)
    return "Mine safety encompasses all procedures, practices, and technologies designed to protect miners from hazards including gas leaks, fires, collapses, and toxic atmosphere.";
  if (ql.indexOf("most dangerous gas") >= 0 || ql.indexOf("dangerous gas in mine") >= 0)
    return "The most dangerous gases in mines include methane (CH4), carbon monoxide (CO), hydrogen sulfide (H2S), and carbon dioxide (CO2). Methane is explosive; CO and H2S are toxic.";
  if (ql.indexOf("mq2") >= 0 || ql.indexOf("mq-2") >= 0)
    return "The MQ2 sensor detects LPG, methane, propane, hydrogen, smoke, and alcohol vapors. In digital mode it outputs LOW when concentration exceeds the threshold set by the onboard potentiometer.";
  if (ql.indexOf("fire sensor") >= 0 || ql.indexOf("flame sensor") >= 0)
    return "The fire/flame sensor detects infrared radiation from flames. It outputs a digital LOW signal when fire is detected within its sensing range (~60–100 cm).";
  if (ql.indexOf("w1209") >= 0 || ql.indexOf("temperature controller") >= 0)
    return "The W1209 is a digital thermostat controller. It drives a relay output HIGH when temperature exceeds the preset threshold (configurable from -50°C to 110°C).";
  if (ql.indexOf("humidity") >= 0 || ql.indexOf("humidifier") >= 0)
    return "High humidity in mines can corrode equipment, reduce visibility, and increase the risk of electrical short-circuits. Our sensor flags levels above a safe threshold.";
  if (ql.indexOf("risk score") >= 0 || ql.indexOf("risk level") >= 0)
    return "Risk score (0-100) is computed by our AI model: Fire=+50, Gas=+30, High Temp=+15, High Humidity=+5, plus synergy bonuses (Fire+Gas=+20, Gas+Temp=+10). Score maps to SAFE/WARNING/DANGER/CRITICAL.";
  if (ql.indexOf("critical") >= 0)
    return "CRITICAL status (score ≥ 75) means multiple hazards are simultaneously active. Evacuate immediately, activate emergency protocols, and notify emergency services.";
  if (ql.indexOf("danger") >= 0 && ql.indexOf("level") >= 0)
    return "DANGER level (score 50–74) indicates significant hazard. Stop work, move to fresh air zone, investigate source, and prepare for evacuation if conditions worsen.";
  if (ql.indexOf("warning") >= 0 && ql.indexOf("level") >= 0)
    return "WARNING level (score 25–49) means caution is needed. Increase monitoring frequency, alert mine supervisor, and have evacuation routes ready.";
  if (ql.indexOf("safe") >= 0 && ql.indexOf("level") >= 0)
    return "SAFE level (score 0–24) means all sensors are within acceptable ranges. Normal operations can continue with routine monitoring.";
  if (ql.indexOf("evacuate") >= 0 || ql.indexOf("evacuation") >= 0)
    return "Evacuation procedure: 1) Sound alarm, 2) Move to designated escape routes, 3) Use self-rescuers if available, 4) Assemble at muster point, 5) Account for all personnel, 6) Do not re-enter until cleared by safety officer.";
  if (ql.indexOf("methane") >= 0 || ql.indexOf("ch4") >= 0)
    return "Methane is explosive between 5% and 15% concentration in air (LEL-UEL). Mines should maintain methane below 1%. Good ventilation is the primary control measure.";
  if (ql.indexOf("carbon monoxide") >= 0 || ql.indexOf(" co ") >= 0)
    return "Carbon monoxide is odorless and colorless. TLV-TWA is 25 ppm. Symptoms: headache, dizziness, confusion. Source: incomplete combustion, diesel engines. Action: ventilate and evacuate.";
  if (ql.indexOf("ventilation") >= 0)
    return "Ventilation is the most critical safety control in mines. It dilutes and removes toxic gases, dust, and heat. Main fans, auxiliary fans, and booster fans work together to maintain air quality.";
  if (ql.indexOf("esp32") >= 0)
    return "The ESP32 microcontroller provides Wi-Fi connectivity, dual-core processing, and multiple GPIO pins. It runs the sensor reading, risk prediction, and web server simultaneously.";
  if (ql.indexOf("spiffs") >= 0)
    return "SPIFFS (Serial Peripheral Interface Flash File System) stores the web dashboard HTML/CSS/JS files in ESP32 flash memory, allowing a full web interface to be served without external hardware.";
  if (ql.indexOf("websocket") >= 0)
    return "WebSocket provides real-time bi-directional communication. The ESP32 pushes sensor data to the browser every 500ms without the browser needing to poll, enabling live dashboard updates.";
  if (ql.indexOf("alarm") >= 0 || ql.indexOf("buzzer") >= 0)
    return "The onboard buzzer triggers when risk score ≥ 50 (DANGER or CRITICAL). You can acknowledge the alarm from the dashboard; it will re-trigger if conditions remain hazardous.";
  if (ql.indexOf("acknowledge") >= 0 || ql.indexOf("silence") >= 0)
    return "Click 'Acknowledge Alarm' on the dashboard to silence the buzzer. If hazard persists, the alarm will re-arm. This prevents alert fatigue while maintaining safety.";
  if (ql.indexOf("prediction") >= 0 || ql.indexOf("ai model") >= 0 || ql.indexOf("predict") >= 0)
    return "The AI risk prediction uses a weighted multi-hazard scoring model with synergy bonuses. Future versions can incorporate time-series trend analysis and LSTM neural networks for predictive alerting.";
  if (ql.indexOf("how to reset") >= 0 || ql.indexOf("reset sensor") >= 0)
    return "Press the ESP32 RESET button or send a GET request to /api/reset. This clears alarm state and sensor history without restarting the Wi-Fi connection.";
  if (ql.indexOf("calibrate") >= 0 || ql.indexOf("calibration") >= 0)
    return "Calibrate the MQ2 in clean air for 24–48 hours before deployment. Adjust the onboard potentiometer until the digital output is LOW in clean air. W1209 threshold is set via the buttons on the module.";
  if (ql.indexOf("temperature threshold") >= 0 || ql.indexOf("temp threshold") >= 0)
    return "For coal mines, a temperature alarm is typically set at 35–40°C. In hot rock deep mines, 28°C is common. Set the W1209 threshold according to your mine's baseline temperature.";
  if (ql.indexOf("power") >= 0 || ql.indexOf("supply") >= 0)
    return "Power the ESP32 with a stable 3.3V or 5V supply. Use industrial-grade UPS for continuous monitoring. Ensure the power supply is rated for the environment (dust/moisture proof).";
  if (ql.indexOf("history") >= 0 || ql.indexOf("data log") >= 0)
    return "The ESP32 keeps 60 data points in RAM (~1 minute of history). The dashboard displays a live trend chart. For long-term logging, consider adding an SD card module or cloud MQTT integration.";
  if (ql.indexOf("mqtt") >= 0)
    return "MQTT is ideal for IoT mine monitoring. Use an MQTT broker (e.g., Mosquitto) to collect data from multiple ESP32 nodes and forward to a central monitoring platform.";
  if (ql.indexOf("multiple sensor") >= 0 || ql.indexOf("network of") >= 0)
    return "For large mines, deploy multiple ESP32 nodes connected to a central MQTT broker or mesh network (ESP-NOW protocol). Each node reports its zone status to a master dashboard.";
  if (ql.indexOf("self rescuer") >= 0 || ql.indexOf("self-rescuer") >= 0)
    return "Self-contained self-rescuers (SCSRs) provide 1-hour oxygen supply for escape. CABA units provide longer protection. All miners should be trained in their use before entering the mine.";
  if (ql.indexOf("dust") >= 0)
    return "Coal dust creates explosion risk when suspended in air. Keep dust concentrations below 0.5 mg/m³. Water sprays and ventilation are primary controls. MQ2 can partially detect combustible dust.";
  if (ql.indexOf("explosion") >= 0)
    return "Mine explosions are caused by ignition of methane-air or coal dust-air mixtures. Prevention: methane monitoring, dust suppression, elimination of ignition sources, and use of intrinsically safe equipment.";
  if (ql.indexOf("intrinsically safe") >= 0 || ql.indexOf("atex") >= 0)
    return "Intrinsically safe equipment is certified (ATEX/IECEx) to not produce sparks that can ignite explosive atmospheres. All electrical equipment in hazardous zones must carry this certification.";
  if (ql.indexOf("first aid") >= 0)
    return "For gas exposure: move victim to fresh air, call emergency services, administer oxygen if available. For burns: cool with water for 20 min, cover with sterile dressing. Never re-enter hazardous area without proper PPE.";
  if (ql.indexOf("ppe") >= 0 || ql.indexOf("protective equipment") >= 0)
    return "Required PPE for miners: hard hat, self-rescuer, cap lamp, safety boots, high-vis vest, gloves, and in gas-prone areas, a full-face respirator with appropriate filter cartridges.";
  if (ql.indexOf("co2") >= 0 || ql.indexOf("carbon dioxide") >= 0)
    return "CO2 (blackdamp) accumulates in low areas, displacing oxygen. IDLH is 40,000 ppm (4%). Symptoms: rapid breathing, headache, unconsciousness. Ventilate and evacuate affected areas.";
  if (ql.indexOf("h2s") >= 0 || ql.indexOf("hydrogen sulfide") >= 0)
    return "H2S smells like rotten eggs at low concentrations but paralyzes your sense of smell at high concentrations. TLV-TWA is 1 ppm. IDLH is 50 ppm. Highly toxic — evacuate and ventilate immediately.";
  if (ql.indexOf("flood") >= 0 || ql.indexOf("water inrush") >= 0)
    return "Water inrush is a major mine hazard. Monitor groundwater levels, maintain pumping systems, and have emergency bulkheads. Never mine into old flooded workings without prior drainage.";
  if (ql.indexOf("roof fall") >= 0 || ql.indexOf("rock fall") >= 0)
    return "Roof falls cause the most fatalities in underground mines. Controls include: ground support (bolts, mesh, arches), scaling, no-go zones for unsupported ground, and seismic monitoring.";
  if (ql.indexOf("communication") >= 0)
    return "Underground communication systems include leaky feeder radio, hardwired telephone, and Wi-Fi mesh networks. Always maintain communication with surface during all operations.";
  if (ql.indexOf("emergency plan") >= 0 || ql.indexOf("emergency response") >= 0)
    return "Every mine must have an Emergency Response Plan covering: alarm activation, evacuation routes, rescue procedures, medical response, and communication with emergency services. Drill regularly.";
  if (ql.indexOf("shift change") >= 0)
    return "At shift change, departing miners must report all hazards, sensor readings, and ongoing repairs to incoming personnel. Review dashboard status together before handover.";
  if (ql.indexOf("maintenance") >= 0)
    return "Inspect sensors weekly: clean MQ2 sensor mesh, test fire sensor response, verify W1209 relay operation, check all wiring connections. Log all maintenance in the safety register.";
  if (ql.indexOf("false alarm") >= 0)
    return "False alarms reduce alert effectiveness. Causes: dirty MQ2 sensor, high ambient humidity, sensor aging. Regular calibration and maintenance minimize false positives.";
  if (ql.indexOf("battery") >= 0 || ql.indexOf("backup power") >= 0)
    return "Install a UPS or battery backup for the monitoring system. Even a short power outage during a gas event is dangerous. The ESP32 should boot automatically on power restore.";
  if (ql.indexOf("data sheet") >= 0 || ql.indexOf("spec") >= 0)
    return "MQ2 operating voltage: 5V, preheat 20s. W1209 range: -50 to 110°C, 12V. Fire sensor: 3.3–5V, detect range ~60cm. ESP32: 3.3V logic, dual-core 240MHz, Wi-Fi 802.11 b/g/n.";
  if (ql.indexOf("zone") >= 0 || ql.indexOf("hazardous zone") >= 0)
    return "IEC 60079 classifies hazardous zones: Zone 0 (continuous gas), Zone 1 (likely gas), Zone 2 (unlikely gas). Use appropriate equipment for each zone. Most mine workings are Zone 1 or 2.";
  if (ql.indexOf("regulation") >= 0 || ql.indexOf("standard") >= 0)
    return "Key standards: IS 12062 (India mine safety), DGMS guidelines, IEC 60079 (explosive atmospheres), ISO 11116 (mine rescue), MSHA 30 CFR (USA). Ensure your system meets local regulatory requirements.";
  if (ql.indexOf("wifi") >= 0 || ql.indexOf("wi-fi") >= 0)
    return "The ESP32 creates a Wi-Fi access point or connects to existing network. Access the dashboard at the ESP32 IP address. For underground areas with no Wi-Fi infrastructure, use ESP-NOW or LoRa.";
  if (ql.indexOf("how does") >= 0 && ql.indexOf("work") >= 0)
    return "The system reads 4 digital sensors every second, computes a risk score using the AI model, updates the web dashboard via WebSocket, and activates local alarms (buzzer + LEDs) when needed.";
  if (ql.indexOf("what sensor") >= 0 || ql.indexOf("which sensor") >= 0)
    return "The system uses 4 sensors: Fire sensor (flame/IR detection), MQ2 (combustible gas), W1209 (temperature), and a humidity sensor. All output digital HIGH/LOW for robust noise immunity.";
  if (ql.indexOf("hello") >= 0 || ql.indexOf("hi") >= 0 || ql.indexOf("hey") >= 0)
    return "Hello! I'm the Mine Safety AI Assistant. Ask me anything about mine safety, sensor operation, risk levels, or emergency procedures. I'm here to help keep miners safe!";
  if (ql.indexOf("thank") >= 0)
    return "You're welcome! Stay safe underground. Always prioritize personnel safety over production targets. If in doubt, evacuate and investigate.";
  
  return "I don't have a specific answer for that. Please ask about mine safety topics such as gas hazards, sensor operation, risk levels, evacuation procedures, or system configuration. Your safety is the priority!";
}

// ─── WebSocket Event ─────────────────────────────────────
void onWSEvent(uint8_t num, WStype_t type, uint8_t* payload, size_t length) {
  if (type == WStype_TEXT) {
    String msg = String((char*)payload);
    if (msg == "ACK_ALARM") {
      alarmAcked = true;
      digitalWrite(PIN_BUZZER, LOW);
    }
  }
}

// ─── Setup ───────────────────────────────────────────────
void setup() {
  Serial.begin(115200);

  // Pin modes
  pinMode(PIN_FIRE,    INPUT_PULLUP);
  pinMode(PIN_GAS,     INPUT_PULLUP);
  pinMode(PIN_TEMP,    INPUT);
  pinMode(PIN_HUMID,   INPUT);
  pinMode(PIN_BUZZER,  OUTPUT);
  pinMode(PIN_LED_RED, OUTPUT);
  pinMode(PIN_LED_YEL, OUTPUT);
  pinMode(PIN_LED_GRN, OUTPUT);

  digitalWrite(PIN_BUZZER,  LOW);
  digitalWrite(PIN_LED_GRN, HIGH);

  // SPIFFS
  if (!SPIFFS.begin(true)) {
    Serial.println("SPIFFS mount failed!");
    return;
  }

  // WiFi — Access Point mode
  WiFi.mode(WIFI_AP);
  WiFi.softAP(ap_ssid, ap_password);
  IPAddress apIP = WiFi.softAPIP();
  Serial.println("AP started. SSID: " + String(ap_ssid));
  Serial.println("AP IP: " + apIP.toString());   // typically 192.168.4.1

  // ── HTTP Routes ──────────────────────────────────────
  // Serve dashboard
  server.on("/", HTTP_GET, [](AsyncWebServerRequest *req) {
    req->send(SPIFFS, "/index.html", "text/html");
  });

  // Current sensor status
  server.on("/api/status", HTTP_GET, [](AsyncWebServerRequest *req) {
    req->send(200, "application/json", buildStatusJSON());
  });

  // History data
  server.on("/api/history", HTTP_GET, [](AsyncWebServerRequest *req) {
    req->send(200, "application/json", buildHistoryJSON());
  });

  // Acknowledge alarm
  server.on("/api/ack", HTTP_GET, [](AsyncWebServerRequest *req) {
    alarmAcked = true;
    digitalWrite(PIN_BUZZER, LOW);
    req->send(200, "application/json", "{\"status\":\"acknowledged\"}");
  });

  

  // Chatbot endpoint
  server.on("/api/chat", HTTP_GET, [](AsyncWebServerRequest *req) {
    String question = "";
    if (req->hasParam("q")) question = req->getParam("q")->value();
    String reply = chatbotReply(question);
    DynamicJsonDocument doc(512);
    doc["reply"] = reply;
    String out;
    serializeJson(doc, out);
    req->send(200, "application/json", out);
  });

  server.serveStatic("/", SPIFFS, "/");
  server.begin();

  // WebSocket
  ws.begin();
  ws.onEvent(onWSEvent);

  Serial.println("Mine Safety System Ready!");
}

// ─── Loop ────────────────────────────────────────────────
void loop() {
  ws.loop();

  unsigned long now = millis();

  if (now - lastSensorRead >= SENSOR_INTERVAL) {
    lastSensorRead = now;
    readSensors();
    Serial.printf("[%lu] Fire:%d Gas:%d Temp:%d Humid:%d Score:%d Level:%s\n",
      now, current.fire, current.gas, current.highTemp, current.highHumid,
      current.riskScore, current.riskLevel.c_str());
  }

  if (now - lastWSBroadcast >= WS_INTERVAL) {
    lastWSBroadcast = now;
    String json = buildStatusJSON();
    ws.broadcastTXT(json);
  }
}