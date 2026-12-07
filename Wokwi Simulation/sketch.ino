
#include <Arduino.h>
#include <DHT.h>
#include <atomic>
#include <esp_task_wdt.h>
#include <esp_system.h>
const int PIN_GAS = 32, PIN_FLAME = 33, PIN_DHT = 4, PIN_BUZZER = 13;
const int PIN_RED = 14, PIN_GREEN = 16, PIN_YELLOW = 17;

const int GAS_WARN = 1200, GAS_DANGER = 1800, FLAME_DANGER = 1800;
const int HYST = 100;                 
const int GAS_RAILED = 4013;         
const int GAS_OPEN = 62;              
const float TEMP_DANGER = 50.0f;      
const float RISE_DANGER = 8.0f;       
const unsigned long CLEAR_MS = 10000; 
enum State { NORMAL, WARNING, DANGER, FAULT };
enum Cause { C_GAS = 1, C_GAS_RAILED = 2, C_FLAME = 4, C_TEMP = 8, C_RISE = 16,
             C_GAS_WARN = 32, C_OPEN = 64, C_DHT = 128 };
struct Detector {
  int gasHigh = 0, flameHigh = 0, openCount = 0;
  bool gasDanger = false, gasWarn = false, flame = false;
  bool dhtOk = true;
  float temp = NAN, hum = NAN;
  float hist[31]; int histLen = 0, histPos = 0;   
  bool hot = false, rising = false;
  bool latched = false;
  unsigned long clearSince = 0;
  unsigned causes = 0;
  void addTemperature(float t, float h) {        
    dhtOk = !(isnan(t) || isnan(h));
    if (!dhtOk) { hot = rising = false; histLen = histPos = 0; return; }
    temp = t; hum = h;
    hist[histPos] = t; histPos = (histPos + 1) % 31;
    if (histLen < 31) histLen++;
    float lowest = t;
    for (int i = 0; i < histLen; i++) if (hist[i] < lowest) lowest = hist[i];
    hot = t >= TEMP_DANGER;
    rising = (t - lowest) >= RISE_DANGER;
  }
  State step(int gas, int flameRaw, unsigned long now, bool latchMode, bool ack) { // every 100 ms
    gasHigh = gas >= GAS_DANGER ? min(gasHigh + 1, 3) : 0;
    if (gasHigh >= 3) gasDanger = true;
    else if (gas < GAS_DANGER - HYST) gasDanger = false;
    if (gas >= GAS_WARN) gasWarn = true;
    else if (gas < GAS_WARN - HYST) gasWarn = false;
    flameHigh = flameRaw >= FLAME_DANGER ? min(flameHigh + 1, 2) : 0;
    if (flameHigh >= 2) flame = true;
    else if (flameRaw < FLAME_DANGER - HYST) flame = false;
    openCount = gas < GAS_OPEN ? min(openCount + 1, 3) : 0;
    causes = 0;
    if (gasDanger) causes |= C_GAS;
    if (gas >= GAS_RAILED) causes |= C_GAS_RAILED;
    if (flame) causes |= C_FLAME;
    if (hot) causes |= C_TEMP;
    if (rising) causes |= C_RISE;
    if (gasWarn) causes |= C_GAS_WARN;
    if (openCount >= 3) causes |= C_OPEN;
    if (!dhtOk) causes |= C_DHT;
    bool danger = causes & (C_GAS | C_GAS_RAILED | C_FLAME | C_TEMP | C_RISE);
    if (!latchMode) latched = false;
    else if (danger) { latched = true; clearSince = 0; }
    else if (latched) {
      if (clearSince == 0) clearSince = now;
      if (ack && now - clearSince >= CLEAR_MS) latched = false;
    }
    if (danger || latched) return DANGER;
    if (causes & (C_OPEN | C_DHT)) return FAULT;
    if (causes & C_GAS_WARN) return WARNING;
    return NORMAL;
  }
};

struct Report { unsigned long ms; int gas, flame; float temp, hum; State state; unsigned causes; bool latch; };
DHT dht(PIN_DHT, DHT22);
Detector det;
QueueHandle_t reportQueue;
TaskHandle_t alarmHandle;
std::atomic<bool> latchMode{false};
std::atomic<bool> ackRequest{false};
const uint32_t WDT_MS = 3000;
const uint32_t HB_MS = 3000;
const uint32_t OFFLINE_MS = 9150;           // 3 missed heartbeats + one 150 ms slot
const EventBits_t ALIVE_SENSOR = 1, ALIVE_ALARM = 2;
const uint32_t RTC_MAGIC = 0x4E455855;
RTC_NOINIT_ATTR uint32_t rtcMagic, rtcResets, rtcLatchMode, rtcLatched;  // survive a reset
EventGroupHandle_t aliveBits;
std::atomic<bool> hangRequest{false};
std::atomic<bool> muteHeartbeat{false};
std::atomic<int> nodeState{NORMAL};
std::atomic<uint32_t> lastHeartbeat{0};
int readAdc(int pin) {                // 16x oversampling
  uint32_t sum = 0;
  for (int i = 0; i < 16; i++) sum += analogRead(pin);
  return sum / 16;
}
// Priority 5, core 1: sample every 100 ms, DHT22 every 2 s
void sensorTask(void *) {
  TickType_t wake = xTaskGetTickCount();
  uint32_t n = 0;
  State last = NORMAL;
  for (;;) {
    if (hangRequest) { for (;;) {} }          // injected fault: infinite loop
    if (n % 20 == 0) det.addTemperature(dht.readTemperature(), dht.readHumidity());
    int gas = readAdc(PIN_GAS);
    int flame = readAdc(PIN_FLAME);
    bool latch = latchMode;
    State s = det.step(gas, flame, millis(), latch, ackRequest.exchange(false));
    rtcLatched = det.latched;
    nodeState = s;
    xEventGroupSetBits(aliveBits, ALIVE_SENSOR);
    xTaskNotify(alarmHandle, (uint32_t)s, eSetValueWithOverwrite);
    if (s != last || n % 5 == 0) {    // print every 500 ms, or at once on change
      Report r{millis(), gas, flame, det.temp, det.hum, s, det.causes, latch};
      xQueueSend(reportQueue, &r, 0);
    }
    last = s;
    n++;
    vTaskDelayUntil(&wake, pdMS_TO_TICKS(100));
  }
}
// Priority 5, core 1: LEDs and siren
void alarmTask(void *) {
  uint32_t v;
  bool sounding = false;
  for (;;) {
    xTaskNotifyWait(0, 0, &v, portMAX_DELAY);
    State s = (State)v;
    xEventGroupSetBits(aliveBits, ALIVE_ALARM);
    digitalWrite(PIN_RED, s == DANGER);
    digitalWrite(PIN_GREEN, s == NORMAL);
    bool blink = (millis() / 300) % 2;
    digitalWrite(PIN_YELLOW, s == WARNING || (s == FAULT && blink));
    if (s == DANGER && !sounding) { tone(PIN_BUZZER, 2000); sounding = true; }
    if (s != DANGER && sounding)  { noTone(PIN_BUZZER); digitalWrite(PIN_BUZZER, LOW); sounding = false; }
  }
}
// Priority 4, core 0: feeds the watchdog only if BOTH safety tasks are alive
void healthTask(void *) {
  esp_task_wdt_add(nullptr);
  for (;;) {
    vTaskDelay(pdMS_TO_TICKS(500));
    EventBits_t b = xEventGroupClearBits(aliveBits, ALIVE_SENSOR | ALIVE_ALARM);
    if ((b & (ALIVE_SENSOR | ALIVE_ALARM)) == (ALIVE_SENSOR | ALIVE_ALARM)) esp_task_wdt_reset();
    else Serial.println("[HEALTH] safety task not responding - watchdog NOT fed");
  }
}
// Priority 3, core 0: node heartbeat every 3 s
void heartbeatTask(void *) {
  const char *NAMES[] = {"NORMAL", "WARNING", "DANGER", "FAULT"};
  uint32_t seq = 0;
  for (;;) {
    vTaskDelay(pdMS_TO_TICKS(HB_MS));
    if (muteHeartbeat) continue;
    Serial.printf("[HB] seq=%lu state=%s uptime=%lus wdt/crash resets=%lu\n",
                  (unsigned long)++seq, NAMES[nodeState.load()], millis() / 1000UL, (unsigned long)rtcResets);
    lastHeartbeat = millis();
  }
}
// Stand-in for the gateway (runs on the same chip, for demonstration only)
void gatewayTask(void *) {
  bool offline = false;
  for (;;) {
    vTaskDelay(pdMS_TO_TICKS(100));
    uint32_t last = lastHeartbeat;            // read before millis()
    uint32_t silent = millis() - last;
    if (!offline && silent > OFFLINE_MS) {
      offline = true;
      Serial.printf("[GATEWAY-SIM] no heartbeat for %.1f s -> node OFFLINE (UNSAFE)\n", silent / 1000.0);
    } else if (offline && silent <= OFFLINE_MS) {
      offline = false;
      Serial.println("[GATEWAY-SIM] heartbeat received -> node back ONLINE");
    }
  }
}
const char *resetName(esp_reset_reason_t r) {
  switch (r) {
    case ESP_RST_POWERON:  return "POWER ON";
    case ESP_RST_SW:       return "SOFTWARE";
    case ESP_RST_PANIC:    return "CRASH (panic)";
    case ESP_RST_INT_WDT:  return "INTERRUPT WATCHDOG";
    case ESP_RST_TASK_WDT: return "TASK WATCHDOG";
    case ESP_RST_WDT:      return "OTHER WATCHDOG";
    case ESP_RST_BROWNOUT: return "BROWN-OUT";
    default:               return "OTHER";
  }
}
void startWatchdog() {
#if ESP_ARDUINO_VERSION_MAJOR >= 3
  esp_task_wdt_config_t cfg = {};
  cfg.timeout_ms = WDT_MS;
  cfg.idle_core_mask = 0;                     // only the health task is subscribed
  cfg.trigger_panic = true;
  if (esp_task_wdt_reconfigure(&cfg) != ESP_OK) esp_task_wdt_init(&cfg);
#else
  esp_task_wdt_init(WDT_MS / 1000, true);
#endif
}
void printCauses(unsigned c) {
  if (c & C_GAS)        Serial.print(" [GAS LEAK]");
  if (c & C_GAS_RAILED) Serial.print(" [GAS ADC RAILED]");
  if (c & C_FLAME)      Serial.print(" [FLAME]");
  if (c & C_TEMP)       Serial.print(" [HIGH TEMP]");
  if (c & C_RISE)       Serial.print(" [FAST TEMP RISE]");
  if ((c & C_GAS_WARN) && !(c & C_GAS)) Serial.print(" [GAS ABOVE WARNING]");
  if (c & C_OPEN)       Serial.print(" [GAS SENSOR OPEN WIRE]");
  if (c & C_DHT)        Serial.print(" [DHT22 READ ERROR]");
}
// Priority 1, core 0: serial monitor
void loggerTask(void *) {
  const char *NAMES[] = {"NORMAL", "WARNING", "DANGER", "FAULT"};
  const char *OUT[] = {"G=ON  buzzer=OFF", "Y=ON  buzzer=OFF", "R=ON  buzzer=ON", "Y=BLINK buzzer=OFF"};
  Report r;
  for (;;) {
    while (Serial.available()) {
      char c = tolower(Serial.read());
      if (c == 'l') { latchMode = !latchMode; rtcLatchMode = latchMode; Serial.printf(">> Latch mode %s\n", latchMode ? "ON" : "OFF"); }
      if (c == 'h') { hangRequest = true; Serial.println(">> Injecting fault: sensor task hangs now"); }
      if (c == 'm') { muteHeartbeat = !muteHeartbeat; Serial.printf(">> Heartbeat %s\n", muteHeartbeat ? "MUTED" : "restored"); }
      if (c == 'a') { ackRequest = true; Serial.println(">> Operator ACK (works after 10 s with no hazard)"); }
    }
    if (xQueueReceive(reportQueue, &r, pdMS_TO_TICKS(50)) == pdTRUE) {
      Serial.printf("t=%6.1fs | GAS %4d (%.2f V) | FLAME %4d (%.2f V) | T %5.1f C  RH %4.1f %% | %-7s | %s",
                    r.ms / 1000.0, r.gas, r.gas * 3.3 / 4095, r.flame, r.flame * 3.3 / 4095,
                    r.temp, r.hum, NAMES[r.state], OUT[r.state]);
      printCauses(r.causes);
      if (r.latch && r.state == DANGER && !(r.causes & (C_GAS | C_GAS_RAILED | C_FLAME | C_TEMP | C_RISE)))
        Serial.print(" [LATCHED - send 'a']");
      Serial.println();
    }
  }
}
void setup() {
  Serial.begin(115200);
  pinMode(PIN_RED, OUTPUT); pinMode(PIN_GREEN, OUTPUT);
  pinMode(PIN_YELLOW, OUTPUT); pinMode(PIN_BUZZER, OUTPUT);
  analogReadResolution(12);
  esp_reset_reason_t why = esp_reset_reason();
  if (rtcMagic != RTC_MAGIC || why == ESP_RST_POWERON) {
    rtcMagic = RTC_MAGIC; rtcResets = rtcLatchMode = rtcLatched = 0;
  } else if (why == ESP_RST_PANIC || why == ESP_RST_INT_WDT || why == ESP_RST_TASK_WDT || why == ESP_RST_WDT) {
    rtcResets++;
  }
  latchMode = rtcLatchMode != 0;
  det.latched = rtcLatched != 0;              // a latched alarm is kept across a reset
  dht.begin();
  Serial.println("\n=== NEXUS Safety Node - live simulation ===");
  Serial.println("Move the sliders / click the DHT22 while running.");
  Serial.println("Serial commands: l = latch mode on/off, a = acknowledge");
  Serial.println("                 h = hang sensor task, m = mute/restore heartbeat");
  Serial.printf("[BOOT] reset reason: %s | wdt/crash resets: %lu | latch mode: %s\n",
                resetName(why), (unsigned long)rtcResets, latchMode ? "ON" : "OFF");
  delay(2000);                        // DHT22 settling time
  reportQueue = xQueueCreate(8, sizeof(Report));
  aliveBits = xEventGroupCreate();
  xTaskCreatePinnedToCore(alarmTask,  "alarm",  3072, nullptr, 5, &alarmHandle, 1);
  xTaskCreatePinnedToCore(sensorTask, "sensor", 4096, nullptr, 5, nullptr, 1);
  xTaskCreatePinnedToCore(loggerTask, "logger", 4096, nullptr, 1, nullptr, 0);
  startWatchdog();
  lastHeartbeat = millis();
  xTaskCreatePinnedToCore(healthTask,    "health",  3072, nullptr, 4, nullptr, 0);
  xTaskCreatePinnedToCore(heartbeatTask, "hb",      3072, nullptr, 3, nullptr, 0);
  xTaskCreatePinnedToCore(gatewayTask,   "gwsim",   3072, nullptr, 2, nullptr, 0);
}
void loop() { vTaskDelay(portMAX_DELAY); }
