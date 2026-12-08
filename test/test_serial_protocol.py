#!/usr/bin/env python3
"""Host check of the serial replies: compiles the real code from src/main.cpp
with stubbed hardware. Needs g++ and one prior `pio run` (for ArduinoJson)."""
import pathlib, subprocess, tempfile

root = pathlib.Path(__file__).resolve().parent.parent
src = (root / "src/main.cpp").read_text()
json_inc = next(root.glob(".pio/libdeps/*/ArduinoJson/src"))


def cut(start, end):
    return src[src.index(start):src.index(end)]


code = r'''
#include <cassert>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <sstream>
#include <string>
#include <ArduinoJson.h>
static uint32_t fakeMs = 1000;
uint32_t millis() { return fakeMs; }
void ledcWrite(int, int) {}
#define constrain(x, a, b) ((x) < (a) ? (a) : (x) > (b) ? (b) : (x))
struct FakeSerial : std::ostringstream { void print(const char *s) { *this << s; } } Serial;
size_t serializeJson(const JsonDocument &d, FakeSerial &o) { std::string s; serializeJson(d, s); o << s; return s.size(); }
int motor1Speed = 0, motor2Speed = 0;
#include "pins.h"
''' + cut("// --- Motor timed-run state ---", "// --- Servo ---") \
    + cut("/*\n * /motor_act", "/*\n * /laser_act") \
    + cut("// Same ack as uc2-esp32", "static String serialBuf;") + r'''
std::string take() { std::string s = Serial.str(); Serial.str(""); return s; }
void act(const char *json) { JsonDocument d; deserializeJson(d, json); handleMotorAct(d); }
void run(uint32_t ms) { fakeMs += ms; checkMotorTimers(); }
std::string frame(const std::string &j) { return "++\n" + j + "\n--\n"; }
std::string done(int id, int pos, int qid) {
    return frame("{\"steppers\":[{\"stepperid\":" + std::to_string(id) + ",\"position\":" +
                 std::to_string(pos) + ",\"isDone\":1}],\"qid\":" + std::to_string(qid) + "}");
}
int main() {
    sendAck(5, true);   assert(take() == frame("{\"qid\":5,\"success\":1}"));
    sendAck(0, true);   assert(take() == frame("{\"qid\":0,\"success\":0}"));
    sendAck(7, false);  assert(take() == frame("{\"qid\":7,\"success\":-1}"));

    act(R"({"qid":1,"motor":{"steppers":[{"stepperid":0,"speed":500,"position":1000}]}})");
    run(999);  assert(take() == "");
    run(1);    assert(take() == done(0, 1000, 1));

    act(R"({"qid":2,"motor":{"steppers":[{"stepperid":0,"speed":500,"position":-300}]}})");
    run(300);  assert(take() == done(0, 700, 2));

    act(R"({"qid":3,"motor":{"steppers":[{"stepperid":0,"speed":500,"position":0,"isabs":1}]}})");
    run(700);  assert(take() == done(0, 0, 3));

    act(R"({"qid":4,"motor":{"steppers":[{"stepperid":1,"speed":500,"isforever":1}]}})");
    run(5000); assert(take() == "");
    act(R"({"qid":6,"motor":{"steppers":[{"stepperid":1,"speed":0}]}})");
    assert(take() == "");  // position comes after the ack, from the loop
    run(0);    assert(take() == done(1, 5000, 6));
    std::cout << "serial protocol OK\n";
}
'''

with tempfile.TemporaryDirectory() as tmp:
    cpp = pathlib.Path(tmp, "t.cpp")
    cpp.write_text(code)
    exe = str(pathlib.Path(tmp, "t"))
    # D-labels are only needed so pins.h parses; none are used by the tested code
    subprocess.run(["g++", "-std=c++17", f"-I{json_inc}", f"-I{root / 'include'}", str(cpp), "-o", exe], check=True)
    subprocess.run([exe], check=True)
