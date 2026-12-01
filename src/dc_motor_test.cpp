#include <Arduino.h>

// Testprogram til 2 DC-motorer (TT-gearmotorer) med L298N H-bro-modul (rødt board)
// Kører i ring: 2 sek frem -> 2 sek bak -> 2 sek stop
// Her sættes pins. EN-pins skal være PWM-pins (~), så vi kan styre farten
const int ENA = 5;   // ENA (fart venstre motor, OUT1/OUT2) - jumperen skal af
const int IN1 = 4;   // IN1
const int IN2 = 3;   // IN2
const int ENB = 6;   // ENB (fart højre motor, OUT3/OUT4) - jumperen skal af
const int IN3 = 9;   // IN3
const int IN4 = 10;  // IN4

const int FART = 255;        // Her sættes farten (0-255). 255 = fuld spænding til motorerne
const int INTERVAL = 2000;   // Her sættes hvor længe hvert trin varer i ms

// Her styres én motor. fart: -255 (fuld bak) til 255 (fuld frem), 0 = stop
void koerMotor(int en, int inA, int inB, int fart) {
  digitalWrite(inA, fart > 0 ? HIGH : LOW);
  digitalWrite(inB, fart < 0 ? HIGH : LOW);
  analogWrite(en, abs(fart));
}

void begge(int fart) {
  koerMotor(ENA, IN1, IN2, fart);
  koerMotor(ENB, IN3, IN4, fart);
}

void setup() {
  Serial.begin(9600);
  pinMode(ENA, OUTPUT);
  pinMode(IN1, OUTPUT);
  pinMode(IN2, OUTPUT);
  pinMode(ENB, OUTPUT);
  pinMode(IN3, OUTPUT);
  pinMode(IN4, OUTPUT);
  begge(0);
  Serial.println("DC-motortest: frem, bak, stop");
}

void loop() {
  Serial.println("Frem");
  begge(FART);
  delay(INTERVAL);

  Serial.println("Bak");
  begge(-FART);
  delay(INTERVAL);

  Serial.println("Stop");
  begge(0);
  delay(INTERVAL);
}
