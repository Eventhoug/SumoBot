#include <Arduino.h>
#include <Servo.h>
#include "sang.h"   // Laves med: node tools/midi2melodi.js <fil.mid> <spor>

// Samler alle testprogrammer, så de kører SAMTIDIG:
// ultralyd, linjesensor, fyrtårn (stepmotor + LED), 2 DC-motorer, servo og lyd (melodi + MIDI-sang skiftes på samme buzzer).
//
// Tricket: ingen delay() noget sted. Hver del har sin egen "opdater"-funktion, som loop()
// kalder hele tiden. Funktionen kigger på millis()/micros() og gør kun noget, når det er tid.
//
// Timere på Uno: tone() bruger Timer2 (pin 3 og 11 kan ikke lave PWM), Servo bruger Timer1
// (pin 9 og 10 kan ikke lave PWM). Det går fint, fordi 3, 9 og 10 kun bruges som tænd/sluk,
// og farten på DC-motorerne styres med pin 5 og 6 (Timer0).

// ===================== Pins =====================
// Ultralyd (HC-SR04)
const int TRIG_PIN = 7;
const int ECHO_PIN = 8;            // Skal være pin 8, fordi interruptet herunder lytter på den
const int LED_PIN = LED_BUILTIN;   // LED på pin 13 lyser, når noget er tæt på

// stepmotor 
const int S_IN1 = A0;
const int S_IN2 = A1;
const int S_IN3 = A2;
const int S_IN4 = A3;
const int FYR_LED = A4;   // LED

// DC-motorer (L298N)
const int ENA = 5;   // Fart venstre (PWM)
const int IN1 = 4;
const int IN2 = 3;
const int ENB = 6;   // Fart højre (PWM)
const int IN3 = 9;
const int IN4 = 10;

// Servo og lyd
const int SERVO_PIN = 11;
const int LYD_PIN = 12;

// Linjesensor (TCRT5000-modul, fx HW-006) ser arenaens sorte kant
const int KANT_PIN = 2;
const int KANT_AKTIV = HIGH;   // DO er HIGH over sort. Er jeres modul omvendt, så skriv LOW her

// ===================== Ultralyd =====================
// pulseIn() venter op til 25 ms, og så ville stepmotoren hakke. I stedet måles ekkoet med et
// pin-change-interrupt på pin 8: det husker tiden, når ECHO går høj, og regner længden ud, når den går lav.
const int MODSTANDER_CM = 30;
const unsigned long MAALE_INTERVAL_MS = 60;   // Min. 60 ms mellem målinger, så gamle ekkoer er væk
const unsigned long PRINT_INTERVAL_MS = 500;

volatile unsigned long ekkoStart = 0;
volatile unsigned long ekkoLaengde = 0;
volatile bool ekkoKlar = false;

long afstandCm = -1;                 // Seneste måling, -1 = intet ekko
unsigned long sidsteMaaling = 0;

// Støj fra DC-motorerne kan give enkelte falske målinger. Derfor skal 3 målinger i træk (ca. 180 ms)
// være enige, før vi skifter mellem "modstander" og "ingen modstander".
const byte STABIL_ANTAL = 3;
bool modstanderSet = false;
byte taetTaeller = 0;
byte vaekTaeller = 0;
unsigned long sidstePrint = 0;

ISR(PCINT0_vect) {
  if (PINB & _BV(PB0)) {             // Pin 8 = PB0 gik høj
    ekkoStart = micros();
  } else {                           // Pin 8 gik lav igen
    ekkoLaengde = micros() - ekkoStart;
    ekkoKlar = true;
  }
}

void ultralydSetup() {
  pinMode(TRIG_PIN, OUTPUT);
  pinMode(ECHO_PIN, INPUT);
  pinMode(LED_PIN, OUTPUT);
  PCICR |= _BV(PCIE0);     // Her slås pin-change-interrupt til for pin 8-13
  PCMSK0 |= _BV(PCINT0);   // ... men kun pin 8
}

void ultralydOpdater(unsigned long nu) {
  if (nu - sidsteMaaling >= MAALE_INTERVAL_MS) {
    sidsteMaaling = nu;

    // Her hentes resultatet af sidste måling (kom der intet ekko, eller over ca. 4 m, er det -1)
    noInterrupts();
    bool klar = ekkoKlar;
    unsigned long tid = ekkoLaengde;
    ekkoKlar = false;
    interrupts();
    // Under 116 µs (2 cm) kan sensoren ikke måle, så det er støj (fx hvis ECHO ikke er forbundet)
    afstandCm = (klar && tid >= 116UL && tid < 25000UL) ? (long)(tid / 58) : -1;

    // Her tælles hvor mange målinger i træk der er tæt / væk
    if (afstandCm >= 0 && afstandCm <= MODSTANDER_CM) {
      vaekTaeller = 0;
      if (taetTaeller < STABIL_ANTAL) taetTaeller++;
      if (taetTaeller >= STABIL_ANTAL) modstanderSet = true;
    } else {
      taetTaeller = 0;
      if (vaekTaeller < STABIL_ANTAL) vaekTaeller++;
      if (vaekTaeller >= STABIL_ANTAL) modstanderSet = false;
    }

    digitalWrite(LED_PIN, modstanderSet ? HIGH : LOW);

    // Her sendes en ny 10 µs puls på TRIG (så kort, at det ikke forstyrrer de andre)
    digitalWrite(TRIG_PIN, LOW);
    delayMicroseconds(2);
    digitalWrite(TRIG_PIN, HIGH);
    delayMicroseconds(10);
    digitalWrite(TRIG_PIN, LOW);
  }

  if (nu - sidstePrint >= PRINT_INTERVAL_MS) {
    sidstePrint = nu;
    if (afstandCm < 0) {
      Serial.println(F("[Ultralyd] Intet ekko"));
    } else {
      Serial.print(F("[Ultralyd] "));
      Serial.print(afstandCm);
      Serial.println(afstandCm <= MODSTANDER_CM ? F(" cm  <-- MODSTANDER!") : F(" cm"));
    }
  }
}

// ===================== Fyrtårn (stepmotor + LED) =====================
// Stepmotoren svinger en arm med LED'en frem og tilbage (90° til hver side) som et fyrtårn.
// LED'en lyser kun, når armen peger fremad (ca. 20° til hver side af midten), så det ligner
// et blink, hver gang "lyset" fejer forbi.
// Ser ultralyden en modstander tættere end MODSTANDER_CM, drejer armen lige frem og bliver der,
// og LED'en blinker hurtigt (alarm). Når modstanderen er væk, fejer armen igen.
// VIGTIGT: armen skal pege lige frem, når robotten tændes. Det er nulpunktet.
const int TRIN_PR_OMGANG = 2048;
const int SVING_TRIN = TRIN_PR_OMGANG / 4;         // 512 trin = 90° til hver side
const int BLINK_ZONE_TRIN = TRIN_PR_OMGANG / 18;   // 113 trin = ca. 20° til hver side af midten
const int STEP_RPM = 12;                            // 28BYJ-48 kan ca. 15 omgange/min, 12 er sikkert
const unsigned long STEP_INTERVAL_US = 60000000UL / ((unsigned long)TRIN_PR_OMGANG * STEP_RPM);  // ≈ 2441 µs
const unsigned long ALARM_BLINK_MS = 100;           // LED skifter hvert 100 ms ved alarm

// Her er spolerækkefølgen (to spoler tændt ad gangen) - den samme som Stepper-biblioteket brugte
const byte SPOLER[4][4] = {
  {HIGH, HIGH, LOW,  LOW },
  {LOW,  HIGH, HIGH, LOW },
  {LOW,  LOW,  HIGH, HIGH},
  {HIGH, LOW,  LOW,  HIGH},
};

int armPos = 0;               // Hvor armen er nu, i trin (0 = lige frem, + = højre, - = venstre)
int armMaal = SVING_TRIN;     // Hvor armen er på vej hen
int stepFase = 0;             // Hvor i SPOLER-tabellen vi er
unsigned long stepSidsteUs = 0;
bool alarm = false;           // true = modstander set, armen peger frem
bool spolerTaendt = false;

void skrivSpoler(byte a, byte b, byte c, byte d) {
  digitalWrite(S_IN1, a);
  digitalWrite(S_IN2, b);
  digitalWrite(S_IN3, c);
  digitalWrite(S_IN4, d);
}

void tagTrin(int retning) {
  stepFase = (retning > 0) ? (stepFase + 1) % 4 : (stepFase + 3) % 4;
  skrivSpoler(SPOLER[stepFase][0], SPOLER[stepFase][1], SPOLER[stepFase][2], SPOLER[stepFase][3]);
  armPos += retning;
  spolerTaendt = true;
}

void stepperSetup() {
  pinMode(S_IN1, OUTPUT);
  pinMode(S_IN2, OUTPUT);
  pinMode(S_IN3, OUTPUT);
  pinMode(S_IN4, OUTPUT);
  pinMode(FYR_LED, OUTPUT);
  skrivSpoler(LOW, LOW, LOW, LOW);
  Serial.println(F("[Fyrtaarn] Starter (armen skal pege lige frem ved start)"));
}

void stepperOpdater(unsigned long nu, unsigned long nuUs) {
  // Her tjekkes om ultralyden ser en modstander
  bool modstander = modstanderSet;   // Filtreret, så enkelte støj-målinger ikke får armen til at hoppe
  if (modstander != alarm) {
    alarm = modstander;
    if (alarm) {
      Serial.println(F("[Fyrtaarn] Modstander! Armen peger frem"));
    } else {
      Serial.println(F("[Fyrtaarn] Fejer igen"));
      armMaal = (armPos >= 0) ? SVING_TRIN : -SVING_TRIN;   // Fortsæt svinget til den side, armen er på
    }
  }
  if (alarm) {
    armMaal = 0;
  }

  // Her flyttes armen ét trin, når det er tid
  if (nuUs - stepSidsteUs >= STEP_INTERVAL_US) {
    stepSidsteUs = nuUs;
    if (armPos != armMaal) {
      tagTrin(armMaal > armPos ? 1 : -1);
    } else if (!alarm) {
      armMaal = -armMaal;   // Yderpunkt nået, så vender armen
    } else if (spolerTaendt) {
      skrivSpoler(LOW, LOW, LOW, LOW);   // Armen står stille og peger frem: sluk spolerne, så de ikke bliver varme
      spolerTaendt = false;
    }
  }

  // Her styres LED'en
  if (alarm) {
    digitalWrite(FYR_LED, ((nu / ALARM_BLINK_MS) % 2) ? HIGH : LOW);
  } else {
    digitalWrite(FYR_LED, (abs(armPos) <= BLINK_ZONE_TRIN) ? HIGH : LOW);
  }
}

// ===================== DC-motorer =====================
// Her vælges om motorerne kører frem -> bak -> stop i ring (true), eller kører testprogrammet herunder (false)
const bool DC_INTERVAL = true;
const int DC_INTERVAL_FART = 255;               // Fart i intervallerne (0-255). 255 = fuld spænding til motorerne
const unsigned long DC_INTERVAL_MS = 2000;      // Hvor længe hvert trin (frem, bak, stop) varer

int dcIntervalTrin = 0;   // 0 = frem, 1 = bak, 2 = stop

struct DcTrin {
  const char *tekst;
  int v, h;          // Fart -255..255
  unsigned int tid;  // ms
};

const DcTrin DC_PROGRAM[] = {
  {"Venstre motor frem",  200,    0, 1500},
  {"Venstre motor bak",  -200,    0, 1500},
  {"Hoejre motor frem",     0,  200, 1500},
  {"Hoejre motor bak",      0, -200, 1500},
  {"Begge frem",          200,  200, 1500},
  {"Begge bak",          -200, -200, 1500},
  {"Drej paa stedet",     200, -200, 1500},
};
const int DC_ANTAL = sizeof(DC_PROGRAM) / sizeof(DC_PROGRAM[0]);

enum DcTilstand { DC_START, DC_KOER, DC_PAUSE, DC_RAMPE, DC_SLUT };
DcTilstand dcTilstand = DC_START;
int dcNr = 0;
int dcRampeFart = 0;
unsigned long dcNaeste = 0;   // Tidspunkt for næste skift

void koerMotor(int en, int inA, int inB, int fart) {
  digitalWrite(inA, fart > 0 ? HIGH : LOW);
  digitalWrite(inB, fart < 0 ? HIGH : LOW);
  analogWrite(en, abs(fart));
}

void venstre(int fart) { koerMotor(ENA, IN1, IN2, fart); }
void hoejre(int fart)  { koerMotor(ENB, IN3, IN4, fart); }
void dcStop() { venstre(0); hoejre(0); }

void dcSetup() {
  pinMode(ENA, OUTPUT);
  pinMode(IN1, OUTPUT);
  pinMode(IN2, OUTPUT);
  pinMode(ENB, OUTPUT);
  pinMode(IN3, OUTPUT);
  pinMode(IN4, OUTPUT);
  dcStop();

  if (DC_INTERVAL) {
    dcIntervalTrin = 0;
    dcNaeste = millis();   // Første trin (frem) starter med det samme
    return;
  }

  Serial.println(F("[DC] Motortest starter om 3 sekunder - loft robotten op!"));
  dcNaeste = millis() + 3000;
}

// Her skiftes mellem frem, bak og stop hvert 2. sekund
void dcIntervalOpdater(unsigned long nu) {
  if ((long)(nu - dcNaeste) < 0) {
    return;   // Ikke tid endnu
  }

  switch (dcIntervalTrin) {
    case 0:
      Serial.println(F("[DC] Frem"));
      venstre(DC_INTERVAL_FART);
      hoejre(DC_INTERVAL_FART);
      break;
    case 1:
      Serial.println(F("[DC] Bak"));
      venstre(-DC_INTERVAL_FART);
      hoejre(-DC_INTERVAL_FART);
      break;
    case 2:
      Serial.println(F("[DC] Stop"));
      dcStop();
      break;
  }

  dcIntervalTrin = (dcIntervalTrin + 1) % 3;
  dcNaeste = nu + DC_INTERVAL_MS;
}

void dcOpdater(unsigned long nu) {
  if (DC_INTERVAL) {
    dcIntervalOpdater(nu);
    return;
  }
  if ((long)(nu - dcNaeste) < 0) {
    return;   // Ikke tid endnu
  }

  switch (dcTilstand) {
    case DC_START:
    case DC_PAUSE:
      if (dcTilstand == DC_PAUSE) {
        dcNr++;
      }
      if (dcNr < DC_ANTAL) {
        Serial.print(F("[DC] "));
        Serial.println(DC_PROGRAM[dcNr].tekst);
        venstre(DC_PROGRAM[dcNr].v);
        hoejre(DC_PROGRAM[dcNr].h);
        dcNaeste = nu + DC_PROGRAM[dcNr].tid;
        dcTilstand = DC_KOER;
      } else {
        Serial.println(F("[DC] Fart op fra 0 til 255"));
        dcRampeFart = 0;
        dcNaeste = nu;
        dcTilstand = DC_RAMPE;
      }
      break;

    case DC_KOER:
      dcStop();
      dcNaeste = nu + 500;   // Kort pause, så motorerne ikke skifter retning på fuld fart
      dcTilstand = DC_PAUSE;
      break;

    case DC_RAMPE:
      if (dcRampeFart <= 255) {
        venstre(dcRampeFart);
        hoejre(dcRampeFart);
        dcRampeFart += 5;
        dcNaeste = nu + 80;
      } else {
        dcStop();
        Serial.println(F("[DC] --- Testen starter forfra om 3 sekunder ---"));
        dcNaeste = nu + 3000;
        dcTilstand = DC_SLUT;
      }
      break;

    case DC_SLUT:
      dcNr = 0;
      dcTilstand = DC_START;
      dcNaeste = nu;
      break;
  }
}

// ===================== Servo =====================
Servo servo;

struct ServoPos {
  int vinkel;
  unsigned int vent;
};

// -1 betyder "langsom sving 0 -> 180 -> 0" på det sted i programmet
const ServoPos SERVO_PROGRAM[] = {
  {0, 1000}, {90, 1000}, {180, 1000}, {90, 1000}, {-1, 0}, {90, 2000},
};
const int SERVO_ANTAL = sizeof(SERVO_PROGRAM) / sizeof(SERVO_PROGRAM[0]);

int servoNr = 0;
int servoSving = -1;          // -1 = ikke i gang med sving, 0..360 = hvor langt i svinget
unsigned long servoNaeste = 0;

void servoSetup() {
  servo.attach(SERVO_PIN);
  servo.write(90);   // Her starter servoen i midten
  Serial.println(F("[Servo] Servotest startet"));
  servoNaeste = millis() + 1000;
}

void servoOpdater(unsigned long nu) {
  if ((long)(nu - servoNaeste) < 0) {
    return;
  }

  if (servoSving >= 0) {
    // 0..180 er op, 181..360 er ned igen. 1 grad hvert 15. ms
    servo.write(servoSving <= 180 ? servoSving : 360 - servoSving);
    servoSving++;
    if (servoSving > 360) {
      servoSving = -1;
      servoNr = (servoNr + 1) % SERVO_ANTAL;
    }
    servoNaeste = nu + 15;
    return;
  }

  const ServoPos &p = SERVO_PROGRAM[servoNr];
  if (p.vinkel < 0) {
    Serial.println(F("[Servo] Langsom sving"));
    servoSving = 0;
    servoNaeste = nu;
  } else {
    Serial.print(F("[Servo] Vinkel: "));
    Serial.println(p.vinkel);
    servo.write(p.vinkel);
    servoNaeste = nu + p.vent;
    servoNr = (servoNr + 1) % SERVO_ANTAL;
  }
}

// ===================== Lyd =====================
// Melodi og MIDI-sang deler én buzzer, så de spilles på skift: melodi, pause, sang, pause, ...
// tone(pin, hz, ms) stopper selv tonen igen, så her skal vi kun huske, hvornår næste node starter.
#define PAUSE 0
#define C4 262
#define D4 294
#define DS4 311
#define F4 349
#define G4 392
#define GS4 415
#define AS4 466
#define C5 523
#define D5 587
#define DS5 622
#define F5 698
#define G5 784

const int TEMPO = 140;
const int SLAG_MS = 60000 / TEMPO;

const int MELODI[] PROGMEM = {
  C5, 8,  C5, 16, C5, 16, DS5, 8, C5, 8,   AS4, 8, G4, 8,  PAUSE, 4,
  C5, 8,  C5, 16, C5, 16, DS5, 8, F5, 8,   DS5, 8, D5, 8,  PAUSE, 4,
  G5, 8,  F5, 8,  DS5, 8, D5, 8,  C5, 8,   AS4, 8, C5, 4,
  GS4, 8, AS4, 8, C5, 8,  PAUSE, 8, G4, 2,
  C4, 8,  PAUSE, 8, C4, 16, C4, 16, DS4, 8, F4, 8, G4, 8, F4, 8, DS4, 4,
};
const int MELODI_ANTAL = sizeof(MELODI) / sizeof(MELODI[0]) / 2;

enum LydTilstand { LYD_START, LYD_MELODI, LYD_SANG };
LydTilstand lydTilstand = LYD_START;
bool naesteErSang = false;
uint16_t lydNode = 0;
unsigned long lydNaeste = 0;

void lydSetup() {
  pinMode(LYD_PIN, OUTPUT);
  Serial.println(F("[Lyd] Bip"));
  tone(LYD_PIN, 1000, 300);   // Kort bip, så vi ved den virker
  lydNaeste = millis() + 1000;
}

void lydOpdater(unsigned long nu) {
  if ((long)(nu - lydNaeste) < 0) {
    return;
  }

  switch (lydTilstand) {
    case LYD_START:
      lydNode = 0;
      if (naesteErSang) {
        Serial.print(F("[Lyd] Spiller sang ("));
        Serial.print(SANG_ANTAL);
        Serial.println(F(" noder)"));
        lydTilstand = LYD_SANG;
      } else {
        Serial.println(F("[Lyd] Spiller melodi"));
        lydTilstand = LYD_MELODI;
      }
      naesteErSang = !naesteErSang;
      lydNaeste = nu;
      break;

    case LYD_MELODI:
      if (lydNode < MELODI_ANTAL) {
        int hz = pgm_read_word(&MELODI[lydNode * 2]);
        int laengde = (SLAG_MS * 4) / (int)pgm_read_word(&MELODI[lydNode * 2 + 1]);
        if (hz != PAUSE) {
          tone(LYD_PIN, hz, laengde * 9 / 10);   // 90 % lyd, 10 % stilhed
        }
        lydNaeste = nu + laengde;
        lydNode++;
      } else {
        noTone(LYD_PIN);
        lydNaeste = nu + 3000;
        lydTilstand = LYD_START;
      }
      break;

    case LYD_SANG:
      if (lydNode < SANG_ANTAL) {
        uint16_t hz = pgm_read_word(&SANG[lydNode * 2]);
        uint16_t ms = pgm_read_word(&SANG[lydNode * 2 + 1]);
        if (hz > 0) {
          tone(LYD_PIN, hz, (ms > 40) ? ms - 10 : ms);   // 10 ms hul, så ens toner i træk kan høres
        }
        lydNaeste = nu + ms;
        lydNode++;
      } else {
        noTone(LYD_PIN);
        lydNaeste = nu + 3000;
        lydTilstand = LYD_START;
      }
      break;
  }
}

// ===================== Linjesensor =====================
// Her læses den digitale udgang (DO). Lysdioden på modulet viser det samme, og potmeteret
// på modulet justeres, så den skifter mellem hvid arena og sort kant.
bool kantSet = false;

void linjeSetup() {
  pinMode(KANT_PIN, INPUT);
  Serial.println(F("[Linje] Linjesensor startet"));
}

// Støj fra DC-motorerne kan få sensoren til at flimre. Derfor skal den vise det samme i 20 ms,
// før vi tror på den. Ellers bliver der skrevet hundredvis af linjer, og så hakker stepmotoren.
const unsigned long KANT_STABIL_MS = 20;
bool kantRaa = false;
unsigned long kantSkiftTid = 0;

void linjeOpdater() {
  unsigned long nu = millis();
  bool sort = (digitalRead(KANT_PIN) == KANT_AKTIV);
  if (sort != kantRaa) {   // Sensoren har lige skiftet: start forfra med at vente
    kantRaa = sort;
    kantSkiftTid = nu;
  }
  if (sort != kantSet && nu - kantSkiftTid >= KANT_STABIL_MS) {   // Stabil i 20 ms: så tror vi på den
    kantSet = sort;
    Serial.println(sort ? F("[Linje] SORT KANT! (her skal robotten bakke)") : F("[Linje] Hvid arena"));
  }
}

// ===================== Hovedprogram =====================
void setup() {
  Serial.begin(115200);   // Hurtigere end 9600, så Serial.print ikke bremser de andre dele
  Serial.println(F("Alle tests koerer samtidig"));
  ultralydSetup();
  linjeSetup();
  stepperSetup();
  dcSetup();
  servoSetup();
  lydSetup();
}

void loop() {
  unsigned long nu = millis();
  unsigned long nuUs = micros();

  ultralydOpdater(nu);
  linjeOpdater();
  stepperOpdater(nu, nuUs);
  dcOpdater(nu);
  servoOpdater(nu);
  lydOpdater(nu);
}
