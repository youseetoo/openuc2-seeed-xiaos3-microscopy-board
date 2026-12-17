/*
 * XIAO ESP32S3/C3 Microscopy Board -- Webserver + UC2 Serial Controller
 * Serial protocol mirrors uc2-esp32 JSON interface (115200 baud).
 */

#include <Arduino.h>
#include <WiFi.h>
#include <WebServer.h>
#include <DNSServer.h>
#include <Wire.h>
#include <Adafruit_NeoPixel.h>
#include <ArduinoJson.h>
#include "pins.h"
#include "website.h"
#include "image.h"

#define STA_MODE      false
#define WIFI_SSID     "YourSSID"
#define WIFI_PASSWORD "YourPassword"
#define AP_SSID       "openUC2-Microscope"
#define AP_PASSWORD   ""

DNSServer dnsServer;
static const byte DNS_PORT = 53;

WebServer server(80);
Adafruit_NeoPixel strip(NEOPIXELS, NEOPIXEL_PIN, NEO_GRB + NEO_KHZ800);

int     motor1Speed = 0, motor2Speed = 0;
int     servo1Angle = 90, servo2Angle = 90;
uint8_t npR = 0, npG = 0, npB = 0, npBrightness = 255;
bool    ledOn = false;

#ifndef NO_TOUCH
static bool     prevT1 = false, prevT2 = false;
static uint32_t lastT1 = 0, lastT2 = 0;
static const uint32_t DEBOUNCE_MS = 300;
#endif

// --- Motor timed-run state ---

struct MotorJob {
    int      speed;   // signed -1023..1023
    uint32_t endMs;   // 0 = run forever
    bool     active;
    int      qid;     // reported when the job finishes
};
static MotorJob motorJob[2] = {};

static const int MOTOR_CH_A[2] = { MOTOR_1_CH_A, MOTOR_2_CH_A };
static const int MOTOR_CH_B[2] = { MOTOR_1_CH_B, MOTOR_2_CH_B };
static const int MOTOR_DIR[2]  = { MOTOR_1_DIR,  MOTOR_2_DIR  };

// "position" is signed on-time in ms since boot (no encoders)
static int32_t  motorPos[2]   = {};
static uint32_t motorSince[2] = {};

// Call before every speed change: books the time run at the old speed.
void updateMotorPos(int id) {
    uint32_t now = millis();
    int speed = id == 0 ? motor1Speed : motor2Speed;
    if (speed > 0) motorPos[id] += now - motorSince[id];
    if (speed < 0) motorPos[id] -= now - motorSince[id];
    motorSince[id] = now;
}

// uc2-esp32 framing: ++ / json / --
void reply(const JsonDocument &doc) {
    Serial.print("++\n");
    serializeJson(doc, Serial);
    Serial.print("\n--\n");
}

void addStepper(JsonArray steppers, int id) {
    updateMotorPos(id);
    JsonObject s = steppers.add<JsonObject>();
    s["stepperid"] = id;
    s["position"]  = motorPos[id];
    s["isDone"]    = motorJob[id].active ? 0 : 1;
}

void sendMotorDone(int id, int qid) {
    JsonDocument out;
    addStepper(out["steppers"].to<JsonArray>(), id);
    out["qid"] = qid;
    reply(out);
}

void runMotor(int id, int speed) {
    updateMotorPos(id);
    speed = constrain(speed, -1023, 1023);
    int pwm = abs(speed);
    if (speed * MOTOR_DIR[id] >= 0) { ledcWrite(MOTOR_CH_A[id], pwm); ledcWrite(MOTOR_CH_B[id], 0); }
    else                            { ledcWrite(MOTOR_CH_A[id], 0);   ledcWrite(MOTOR_CH_B[id], pwm); }
    if (id == 0) motor1Speed = speed;
    else         motor2Speed = speed;
}

void stopMotor(int id) {
    updateMotorPos(id);
    ledcWrite(MOTOR_CH_A[id], 0);
    ledcWrite(MOTOR_CH_B[id], 0);
    motorJob[id].active = false;
    if (id == 0) motor1Speed = 0;
    else         motor2Speed = 0;
}

void checkMotorTimers() {
    uint32_t now = millis();
    for (int i = 0; i < 2; i++) {
        if (motorJob[i].active && motorJob[i].endMs > 0 && now >= motorJob[i].endMs) {
            stopMotor(i);
            sendMotorDone(i, motorJob[i].qid);
        }
    }
}

// --- Servo ---

// Servo pins double as laser 3/4. Both servo channels share one LEDC timer,
// so the pair switches between 50 Hz servo mode and 1 kHz laser mode together.
static bool servoPinsAsLaser = false;
void setServo(int channel, int angle);

void setServoPinsLaserMode(bool laser) {
    if (servoPinsAsLaser == laser) return;
    servoPinsAsLaser = laser;
    ledcSetup(SERVO_CH_1, laser ? MOTOR_FREQ : SERVO_FREQ, laser ? MOTOR_RES : SERVO_RES);
    ledcSetup(SERVO_CH_2, laser ? MOTOR_FREQ : SERVO_FREQ, laser ? MOTOR_RES : SERVO_RES);
    if (laser) {
        ledcWrite(SERVO_CH_1, 0);
        ledcWrite(SERVO_CH_2, 0);
    } else {
        setServo(SERVO_CH_1, servo1Angle);
        setServo(SERVO_CH_2, servo2Angle);
    }
}

void setServo(int channel, int angle) {
    setServoPinsLaserMode(false);
    angle = constrain(angle, 0, 180);
    long periodUs = 1000000L / SERVO_FREQ;
    long pulseUs  = map(angle, 0, 180, SERVO_US_MIN, SERVO_US_MAX);
    long duty     = (pulseUs * ((1 << SERVO_RES) - 1)) / periodUs;
    ledcWrite(channel, (uint32_t)duty);
}

// --- NeoPixel ---

void updateNeopixel() {
    strip.setBrightness(npBrightness);
    strip.setPixelColor(0, strip.Color(npR, npG, npB));
    strip.show();
}

// --- UC2 serial JSON protocol ---

/*
 * /motor_act
 *   speed    : PWM magnitude 0-1023
 *   position : on-time in ms; sign sets direction (neg = reverse)
 *   isabs    : 1 = position is a target on the signed on-time counter
 *   isforever: 1 = run until next command stops it
 * Every non-forever command ends with a position message carrying its qid.
 */
void handleMotorAct(JsonDocument &doc) {
    int qid = doc["qid"] | 0;
    JsonArray steppers = doc["motor"]["steppers"].as<JsonArray>();
    for (JsonObject s : steppers) {
        int id = s["stepperid"] | -1;
        if (id < 0 || id > 1) continue;
        int  spd       = constrain((int)(s["speed"] | 0), 0, 1023);
        int  pos       = s["position"] | 0;
        bool isforever = (s["isforever"] | 0) != 0;

        if (isforever && spd > 0) {
            int dir = (pos < 0) ? -1 : 1;  // position sign sets direction; default forward
            motorJob[id] = { spd * dir, 0, true, qid };
            runMotor(id, spd * dir);
            continue;
        }
        updateMotorPos(id);
        int32_t  delta = (s["isabs"] | 0) ? pos - motorPos[id] : pos;
        uint32_t dur   = spd > 0 ? abs(delta) : 0;
        int      run   = dur == 0 ? 0 : (delta > 0 ? spd : -spd);
        // dur 0 (stop) still goes through checkMotorTimers, so the position follows the ack
        motorJob[id] = { run, millis() + dur, true, qid };
        runMotor(id, run);
    }
}

// /motor_get — current position of both motors
void handleMotorGet(int qid) {
    JsonDocument out;
    JsonArray steppers = out["motor"]["steppers"].to<JsonArray>();
    addStepper(steppers, 0);
    addStepper(steppers, 1);
    out["qid"] = qid;
    reply(out);
}

/*
 * /laser_act  — val 0-1023 PWM duty
 *   laser 0 → NeoPixel white (val → brightness 0-255)
 *   laser 1 → H-bridge 1 (IN1 = PWM, IN2 = low)
 *   laser 2 → H-bridge 2 (IN1 = PWM, IN2 = low)
 *   laser 3 → servo_1 pin (D7)   laser 4 → servo_2 pin (D8)
 *   {"task":"/laser_act","laser":{"laserval":[{"pin":1,"val":512}]},"qid":1}
 */
void handleLaserAct(JsonDocument &doc) {
    JsonArray laserval = doc["laser"]["laserval"].as<JsonArray>();
    for (JsonObject lv : laserval) {
        int pin = lv["pin"] | -1;
        int val = constrain((int)(lv["val"] | 0), 0, 1023);
        if (pin == 0) {
            strip.setBrightness((uint8_t)map(val, 0, 1023, 0, 255));
            if (val > 0) strip.fill(strip.Color(255, 255, 255));
            else         strip.clear();
            strip.show();
            ledOn = val > 0;
        } else if (pin == 1 || pin == 2) {
            int id = pin - 1;
            stopMotor(id);
            ledcWrite(MOTOR_CH_A[id], val);
            ledcWrite(MOTOR_CH_B[id], 0);
        } else if (pin == 3 || pin == 4) {
            setServoPinsLaserMode(true);
            ledcWrite(pin == 3 ? SERVO_CH_1 : SERVO_CH_2, val);
        }
    }
}

/*
 * /ledarr_act
 *   action "off"    : all LEDs off
 *   action "fill"   : fill strip with r,g,b
 *   action "single" : set ledIndex to r,g,b
 */
void handleLedarrAct(JsonDocument &doc) {
    strip.setBrightness(255);  // serial path always full range
    const char* action = doc["led"]["action"] | "";
    if (strcmp(action, "off") == 0) {
        strip.clear();
        strip.show();
        ledOn = false;
    } else if (strcmp(action, "fill") == 0) {
        uint8_t r = doc["led"]["r"] | 0;
        uint8_t g = doc["led"]["g"] | 0;
        uint8_t b = doc["led"]["b"] | 0;
        npR = r; npG = g; npB = b;
        for (int i = 0; i < NEOPIXELS; i++)
            strip.setPixelColor(i, strip.Color(r, g, b));
        strip.show();
        ledOn = true;
    } else if (strcmp(action, "single") == 0) {
        int     idx = doc["led"]["ledIndex"] | 0;
        uint8_t r   = doc["led"]["r"] | 0;
        uint8_t g   = doc["led"]["g"] | 0;
        uint8_t b   = doc["led"]["b"] | 0;
        if (idx >= 0 && idx < NEOPIXELS)
            strip.setPixelColor(idx, strip.Color(r, g, b));
        strip.show();
    }
}

/*
 * /state_get — same field names as uc2-esp32
 *   {"task":"/state_get","qid":1}   optional: "isBusy":1 or "heap":1
 */
void handleStateGet(JsonDocument &doc, int qid) {
    JsonDocument out;
    JsonObject st = out["state"].to<JsonObject>();
    if (!doc["isBusy"].isNull()) {
        st["isBusy"] = (motorJob[0].active || motorJob[1].active) ? 1 : 0;
    } else if (!doc["heap"].isNull()) {
        st["heap"] = ESP.getFreeHeap();
    } else {
        st["identifier_name"]   = "UC2_XIAO_Microscope";
        st["identifier_id"]     = "V2.0";
        st["identifier_date"]   = __DATE__ " " __TIME__;
        st["identifier_author"] = "BD";
        st["IDENTIFIER_NAME"]   = "uc2-esp";
        st["configIsSet"]       = 0;
#ifdef CONFIG_IDF_TARGET_ESP32C3
        st["pindef"]            = "xiao_microscopy_board_c3";
#else
        st["pindef"]            = "xiao_microscopy_board_s3";
#endif
    }
    out["qid"] = qid;
    reply(out);
}

// Same ack as uc2-esp32: success follows the sign of qid
void sendAck(int qid, bool known) {
    JsonDocument out;
    out["qid"]     = qid;
    out["success"] = !known ? -1 : (qid > 0) - (qid < 0);
    reply(out);
}

static String serialBuf;

void processSerial() {
    while (Serial.available()) {
        char c = (char)Serial.read();
        if (c == '\n') {
            serialBuf.trim();
            if (serialBuf.length() > 0) {
                JsonDocument doc;
                if (!deserializeJson(doc, serialBuf)) {
                    const char* task = doc["task"] | "";
                    int qid = doc["qid"] | 0;
                    if      (strcmp(task, "/state_get") == 0) handleStateGet(doc, qid);
                    else if (strcmp(task, "/motor_get") == 0) handleMotorGet(qid);
                    else {
                        bool known = true;
                        if      (strcmp(task, "/motor_act")  == 0) handleMotorAct(doc);
                        else if (strcmp(task, "/ledarr_act") == 0) handleLedarrAct(doc);
                        else if (strcmp(task, "/laser_act")  == 0) handleLaserAct(doc);
                        else known = false;
                        sendAck(qid, known);
                    }
                }
            }
            serialBuf = "";
        } else {
            serialBuf += c;
        }
    }
}

// --- HTTP handlers ---

void handleRoot() { server.send_P(200, "text/html", INDEX_HTML); }

void handleLogo() {
    server.sendHeader("Cache-Control", "max-age=86400");
    server.send_P(200, "image/png", (const char*)openuc2_logo_png, openuc2_logo_png_len);
}

void handleNeopixel() {
    npR          = (uint8_t)server.arg("r").toInt();
    npG          = (uint8_t)server.arg("g").toInt();
    npB          = (uint8_t)server.arg("b").toInt();
    npBrightness = (uint8_t)server.arg("brightness").toInt();
    updateNeopixel();
    server.send(200, "text/plain",
        "R=" + String(npR) + " G=" + String(npG) +
        " B=" + String(npB) + " BR=" + String(npBrightness));
}

void handleMotor() {
    int n = server.arg("n").toInt();
    int s = server.arg("speed").toInt();
    if (n == 1 || n == 2) {
        motorJob[n - 1].active = false;  // cancel a pending serial timer
        runMotor(n - 1, s);
    }
    server.send(200, "text/plain", "Motor " + String(n) + " spd=" + String(s));
}

void handleServo() {
    int n = server.arg("n").toInt();
    int a = server.arg("angle").toInt();
    if (n == 1) { servo1Angle = a; setServo(SERVO_CH_1, a); }
    if (n == 2) { servo2Angle = a; setServo(SERVO_CH_2, a); }
    server.send(200, "text/plain", "Servo " + String(n) + " angle=" + String(a));
}

void handleStatus() {
#ifndef NO_TOUCH
    bool t1 = touchRead(TOUCH_PIN_1) > TOUCH_THRESHOLD;
    bool t2 = touchRead(TOUCH_PIN_2) > TOUCH_THRESHOLD;
#else
    bool t1 = false, t2 = false;
#endif
    String ip = (WiFi.getMode() == WIFI_AP) ? WiFi.softAPIP().toString() : WiFi.localIP().toString();
    server.send(200, "application/json",
        "{\"touch1\":" + String(t1 ? "true" : "false") +
        ",\"touch2\":" + String(t2 ? "true" : "false") +
        ",\"ledOn\":"  + String(ledOn ? "true" : "false") +
        ",\"motor1\":" + String(motor1Speed) +
        ",\"motor2\":" + String(motor2Speed) +
        ",\"servo1\":" + String(servo1Angle) +
        ",\"servo2\":" + String(servo2Angle) +
        ",\"ip\":\""   + ip + "\"}");
}

void handleI2CScan() {
    String json = "{\"devices\":[";
    bool first = true;
    for (uint8_t addr = 1; addr < 127; addr++) {
        Wire.beginTransmission(addr);
        if (Wire.endTransmission() == 0) {
            if (!first) json += ",";
            json += String(addr);
            first = false;
        }
    }
    server.send(200, "application/json", json + "]}");
}

void handleCaptive() {
    server.sendHeader("Location", "http://192.168.4.1/", true);
    server.send(302, "text/plain", "");
}

#ifndef NO_TOUCH
void checkTouchToggle() {
    uint32_t now = millis();
    bool cur1 = touchRead(TOUCH_PIN_1) > TOUCH_THRESHOLD;
    bool cur2 = touchRead(TOUCH_PIN_2) > TOUCH_THRESHOLD;
    if (cur1 && !prevT1 && (now - lastT1 > DEBOUNCE_MS)) {
        ledOn = true;
        npR = 255; npG = 255; npB = 255; npBrightness = 200;
        updateNeopixel();
        lastT1 = now;
    }
    if (cur2 && !prevT2 && (now - lastT2 > DEBOUNCE_MS)) {
        ledOn = false;
        npR = 0; npG = 0; npB = 0; npBrightness = 0;
        updateNeopixel();
        lastT2 = now;
    }
    prevT1 = cur1;
    prevT2 = cur2;
}
#endif

void setup() {
    Serial.begin(115200);
    delay(500);
    Serial.println("\n=== openUC2 XIAO Boot ===");
    strip.begin();
    strip.setBrightness(255);
    strip.clear();
    strip.show();
    ledcSetup(MOTOR_1_CH_A, MOTOR_FREQ, MOTOR_RES); ledcAttachPin(MOTOR_1_IN1, MOTOR_1_CH_A);
    ledcSetup(MOTOR_1_CH_B, MOTOR_FREQ, MOTOR_RES); ledcAttachPin(MOTOR_1_IN2, MOTOR_1_CH_B);
    ledcSetup(MOTOR_2_CH_A, MOTOR_FREQ, MOTOR_RES); ledcAttachPin(MOTOR_2_IN1, MOTOR_2_CH_A);
    ledcSetup(MOTOR_2_CH_B, MOTOR_FREQ, MOTOR_RES); ledcAttachPin(MOTOR_2_IN2, MOTOR_2_CH_B);
    ledcSetup(SERVO_CH_1, SERVO_FREQ, SERVO_RES); ledcAttachPin(SERVO_PIN_1, SERVO_CH_1);
    ledcSetup(SERVO_CH_2, SERVO_FREQ, SERVO_RES); ledcAttachPin(SERVO_PIN_2, SERVO_CH_2);
    setServo(SERVO_CH_1, 90);
    setServo(SERVO_CH_2, 90);
    Wire.begin(I2C_SDA_PIN, I2C_SCL_PIN);
#if STA_MODE
    WiFi.mode(WIFI_STA);
    WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
    int retries = 0;
    while (WiFi.status() != WL_CONNECTED && retries++ < 20) { delay(500); Serial.print('.'); }
    if (WiFi.status() != WL_CONNECTED) {
        Serial.println("\nSTA failed, AP fallback");
        WiFi.mode(WIFI_AP);
        WiFi.softAP(AP_SSID);
    } else {
        Serial.println("\nSTA IP: " + WiFi.localIP().toString());
    }
#else
    WiFi.mode(WIFI_AP);
    WiFi.softAP(AP_SSID);
    Serial.println("AP: " + String(AP_SSID) + "  IP: " + WiFi.softAPIP().toString());
#endif
    dnsServer.start(DNS_PORT, "*", WiFi.softAPIP());
    server.on("/",                    HTTP_GET, handleRoot);
    server.on("/logo",                HTTP_GET, handleLogo);
    server.on("/neopixel",            HTTP_GET, handleNeopixel);
    server.on("/motor",               HTTP_GET, handleMotor);
    server.on("/servo",               HTTP_GET, handleServo);
    server.on("/status",              HTTP_GET, handleStatus);
    server.on("/i2c",                 HTTP_GET, handleI2CScan);
    server.on("/generate_204",        HTTP_GET, handleCaptive);
    server.on("/gen_204",             HTTP_GET, handleCaptive);
    server.on("/hotspot-detect.html", HTTP_GET, handleRoot);
    server.on("/connecttest.txt",     HTTP_GET, handleRoot);
    server.on("/ncsi.txt",            HTTP_GET, handleRoot);
    server.onNotFound(handleCaptive);
    server.begin();
    Serial.println("HTTP server + UC2 serial ready");
}

void loop() {
    dnsServer.processNextRequest();
    server.handleClient();
#ifndef NO_TOUCH
    checkTouchToggle();
#endif
    processSerial();
    checkMotorTimers();
    delay(2);
}
