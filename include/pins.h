#pragma once

// ============================================================
// Pin mapping for the openUC2 XIAO microscopy board (U101 schematic)
// D-labels resolve per board (S3 / C3) via the Arduino variant.
// ============================================================
//
//  D-Label | PCB net            | Function
//  --------|--------------------|------------------
//  D0      | TOUCH_1            | Touch input 1
//  D1      | TOUCH_2            | Touch input 2
//  D2      | motor-driver-1_1   | H-bridge 1 IN1
//  D3      | motor-driver-1_2   | H-bridge 1 IN2
//  D4      | I2C_SDA            | I2C data
//  D5      | I2C_SCL            | I2C clock
//  D6      | neopixel           | RGB LED data
//  D7      | servo_1            | Servo 1 PWM / laser 3
//  D8      | servo_2            | Servo 2 PWM / laser 4
//  D9      | motor-driver-2_1   | H-bridge 2 IN1
//  D10     | motor-driver-2_2   | H-bridge 2 IN2

// Touch buttons
#define TOUCH_PIN_1     D0
#define TOUCH_PIN_2     D1

// Motor Driver (H-bridge)
#define MOTOR_1_IN1     D2
#define MOTOR_1_IN2     D3
#define MOTOR_2_IN1     D9
#define MOTOR_2_IN2     D10

// Direction per motor: +1 or -1. Flip if a motor runs the wrong way.
#define MOTOR_1_DIR     1
#define MOTOR_2_DIR     1

// I2C
#define I2C_SDA_PIN     D4
#define I2C_SCL_PIN     D5

// Neopixel
#define NEOPIXEL_PIN    D6
#define NEOPIXELS       1

// Servos
#define SERVO_PIN_1     D7
#define SERVO_PIN_2     D8

// PWM channels (ESP32 LEDC). Channels 2n/2n+1 share a timer,
// so both servo channels switch servo<->laser mode together.
#define SERVO_CH_1      0
#define SERVO_CH_2      1
#define MOTOR_1_CH_A    2
#define MOTOR_1_CH_B    3
#define MOTOR_2_CH_A    4
#define MOTOR_2_CH_B    5

#define SERVO_FREQ      50
#define SERVO_RES       16
#define SERVO_US_MIN    500
#define SERVO_US_MAX    2500

#define MOTOR_FREQ      1000
#define MOTOR_RES       10   // 0-1023 (matches UC2 serial speed range)

// Touch thresholds (tune per hardware)
#define TOUCH_THRESHOLD 40000  // ESP32S3 uses capacitive; higher = touched
