/*
  Sobriety Suite - Arduino UNO R4 WiFi

  Tests:
    1. Breathalyser  (MQ3 gas sensor)
    2. Reaction time (button press)
    3. Heart rate    (MAX30102 via I2C)

  Hardware:
    MQ3 gas sensor      A0
    OLED SSD1306 SPI    MOSI:11  CLK:13  DC:6  CS:7  RST:8
    Button UP           D3
    Button DOWN         D4
    Button SELECT       D15
    Speaker             D2
    MAX30102 HR sensor  SDA / SCL  (I2C)

  Libraries required:
    WiFiS3, Adafruit SSD1306, Adafruit GFX, DFRobot_BloodOxygen_S

  Notes:
    - Uses WiFiS3 (not WiFiNINA) for UNO R4 WiFi.
    - Assumes the Adafruit_SSD1306 SPI workaround has been applied.
    - BAC calibration curve is on the line marked "*** CALIBRATION CURVE ***"
      (search that string to jump straight to it — around line 390).
*/

#include <Wire.h>
#include <SPI.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>
#include <WiFiS3.h>
#include "pitches.h"

#undef ENABLE_DBG
#include "DFRobot_BloodOxygen_S.h"

// ── OLED (SPI) ───────────────────────────────────────────────────────────────
#define OLED_MOSI    11
#define OLED_CLK     13
#define OLED_DC       6
#define OLED_CS       7
#define OLED_RESET    8

// ── Pins ─────────────────────────────────────────────────────────────────────
#define MQ3_PIN       A0
#define BUTTON_UP      3
#define BUTTON_DOWN    4
#define BUTTON_SELECT 15
#define SPEAKER_PIN    2

// ── Display ──────────────────────────────────────────────────────────────────
#define SCREEN_WIDTH  128
#define SCREEN_HEIGHT  64
Adafruit_SSD1306 display(SCREEN_WIDTH, SCREEN_HEIGHT,
  OLED_MOSI, OLED_CLK, OLED_DC, OLED_RESET, OLED_CS);

// ── WiFi AP ──────────────────────────────────────────────────────────────────
char apSSID[] = "SobrietySuite";
char apPass[] = "CHANGE_ME_PASSWORD";  // set your own (8+ characters)
WiFiServer server(80);

// ── Heart rate sensor (I2C address 0x57) ─────────────────────────────────────
DFRobot_BloodOxygen_S_I2C hrSensor(&Wire, 0x57);
#define HR_FAIL_THRESHOLD  130        // BPM — above this = FAIL
#define HR_SAMPLE_DURATION 30000UL    // 30 s measurement window

// ── Breathalyser thresholds (BAC %) ──────────────────────────────────────────
#define BAC_WARN_THRESHOLD  0.02f     // show warning above this
#define BAC_FAIL_THRESHOLD  0.05f     // FAIL above this (EU legal limit)

// ── Reaction time threshold ───────────────────────────────────────────────────
#define REACTION_TIME_LIMIT 500       // ms — faster = PASS

// ── Menu items ────────────────────────────────────────────────────────────────
#define MENU_BREATHALYSER  0
#define MENU_REACTION      1
#define MENU_HEARTRATE     2
#define MENU_VIEW_RESULTS  3
#define MENU_SHOW_IP       4
#define MENU_ITEM_COUNT    5

// ── Per-test results ──────────────────────────────────────────────────────────
struct TestResults {
  bool  breathalyserDone, breathalyserPass;
  float breathalyserValue;      // BAC %
  bool  reactionDone, reactionPass;
  unsigned long reactionTime;   // ms
  bool  heartrateDone, heartratePass;
  int   heartrateValue;         // average BPM
};
TestResults results;

// ── Web display strings (updated after each test, read by /data endpoint) ────
String alcoholResult = "--";
String alcoholBadge = "p", alcoholBadgeText = "pending", alcoholStatus = "awaiting sample";

String reactionResult = "--";
String reactionBadge = "p", reactionBadgeText = "pending", reactionStatus = "awaiting start";

String hrResult = "--";
String hrBadge = "p", hrBadgeText = "pending", hrStatus = "awaiting sample";

String overallResult = "Awaiting tests";
String overallColor  = "#7ab8ff";
String overallSub    = "Run tests on the device";

// ── Pass / fail melodies ──────────────────────────────────────────────────────
int successMelody[]    = { NOTE_C5, NOTE_E5, NOTE_G5, NOTE_C6 };
int successDurations[] = { 8, 8, 8, 4 };
int failMelody[]       = { NOTE_C5, NOTE_G4, NOTE_E4, NOTE_C4 };
int failDurations[]    = { 8, 8, 8, 4 };

// ── Waiting melody (plays during the 30 s breathalyser buffer) ───────────────
// A short, loopable tune: C-E-G-E-C-D-E rest pattern.
int waitMelody[]    = { NOTE_C5, NOTE_E5, NOTE_G5, NOTE_E5, NOTE_C5, NOTE_D5, NOTE_E5, 0 };
int waitDurations[] = { 8, 8, 8, 8, 8, 8, 4, 4 };
#define WAIT_MELODY_NOTES 8


// ═══════════════════════════════════════════════════════════════════════════════
// SETUP
// ═══════════════════════════════════════════════════════════════════════════════
void setup() {
  Serial.begin(9600);

  pinMode(BUTTON_UP,     INPUT_PULLUP);
  pinMode(BUTTON_DOWN,   INPUT_PULLUP);
  pinMode(BUTTON_SELECT, INPUT_PULLUP);
  pinMode(SPEAKER_PIN,   OUTPUT);
  pinMode(MQ3_PIN,       INPUT);

  // Manual OLED reset (required on some UNO R4 builds)
  pinMode(OLED_RESET, OUTPUT);
  digitalWrite(OLED_RESET, HIGH); delay(10);
  digitalWrite(OLED_RESET, LOW);  delay(10);
  digitalWrite(OLED_RESET, HIGH); delay(10);

  if (!display.begin(SSD1306_SWITCHCAPVCC)) { while (true) {} }
  display.setTextColor(SSD1306_WHITE);

  while (!hrSensor.begin()) {
    displayError("HR sensor err");
    delay(1000);
  }
  hrSensor.sensorStartCollect();

  memset(&results, 0, sizeof(results));

  oledBoot("Starting hotspot...");

  if (WiFi.status() == WL_NO_MODULE) { displayError("No WiFi module!"); while (true) {} }
  if (WiFi.beginAP(apSSID, apPass) != WL_AP_LISTENING) { displayError("AP failed!"); while (true) {} }

  delay(2000);
  server.begin();
  Serial.print("AP ready: http://"); Serial.println(WiFi.localIP());

  showWelcomeScreen();
  delay(1500);
  showWarmupCountdown();
}


// ── 10-minute sensor warmup (SELECT skips) ───────────────────────────────────
void showWarmupCountdown() {
  const unsigned long WARMUP_MS = 600000UL;
  unsigned long start = millis();

  while (millis() - start < WARMUP_MS) {
    handleWebClient();
    if (buttonPressed(BUTTON_SELECT)) return;

    unsigned long remaining = WARMUP_MS - (millis() - start);
    int minsLeft = remaining / 60000;
    int secsLeft = (remaining % 60000) / 1000;
    int barWidth  = map(millis() - start, 0, WARMUP_MS, 0, 128);

    display.clearDisplay();
    display.setTextSize(1); display.setCursor(0, 0);
    display.println(F("WARMING UP SENSOR"));
    display.println(F("-----------------"));
    display.println();
    display.setTextSize(2); display.setCursor(24, 22);
    if (minsLeft < 10) display.print(F("0"));
    display.print(minsLeft); display.print(F(":"));
    if (secsLeft < 10) display.print(F("0"));
    display.println(secsLeft);
    display.setTextSize(1); display.setCursor(0, 46);
    display.println(F("SELECT to skip"));
    display.fillRect(0, 56, barWidth, 7, SSD1306_WHITE);
    display.drawRect(0, 56, 128, 7, SSD1306_WHITE);
    display.display();

    delay(250);
  }
}


// ═══════════════════════════════════════════════════════════════════════════════
// MAIN LOOP
// ═══════════════════════════════════════════════════════════════════════════════
void loop() {
  handleWebClient();
  int selected = showMenu();

  switch (selected) {
    case MENU_BREATHALYSER:
      results.breathalyserDone = true;
      results.breathalyserPass = runBreathalyserTest();
      updateBreathalyserWeb();
      updateOverallWeb();
      playMelody(results.breathalyserPass);
      delay(2000);
      break;

    case MENU_REACTION:
      results.reactionDone = true;
      results.reactionPass = runReactionTest();
      updateReactionWeb();
      updateOverallWeb();
      playMelody(results.reactionPass);
      delay(2000);
      break;

    case MENU_HEARTRATE:
      results.heartrateDone = true;
      results.heartratePass = runHeartrateTest();
      updateHeartrateWeb();
      updateOverallWeb();
      playMelody(results.heartratePass);
      delay(2000);
      break;

    case MENU_VIEW_RESULTS:
      showFinalResults();
      while (!buttonPressed(BUTTON_SELECT)) { handleWebClient(); delay(10); }
      memset(&results, 0, sizeof(results));
      resetWebStrings();
      showWelcomeScreen();
      delay(1500);
      break;

    case MENU_SHOW_IP:
      showIPScreen();
      while (!buttonPressed(BUTTON_SELECT)) { handleWebClient(); delay(10); }
      break;
  }
}


// ═══════════════════════════════════════════════════════════════════════════════
// WEB STRING UPDATERS
// ═══════════════════════════════════════════════════════════════════════════════
void updateBreathalyserWeb() {
  alcoholResult = String(results.breathalyserValue, 3) + "%";
  if (results.breathalyserPass) {
    alcoholBadge = "ok"; alcoholBadgeText = "clear"; alcoholStatus = "clear";
  } else if (results.breathalyserValue < BAC_FAIL_THRESHOLD) {
    alcoholBadge = "wn"; alcoholBadgeText = "borderline"; alcoholStatus = "borderline";
  } else {
    alcoholBadge = "fl"; alcoholBadgeText = "elevated"; alcoholStatus = "elevated";
  }
}

void updateReactionWeb() {
  reactionResult = String(results.reactionTime) + " ms";
  if (results.reactionPass) {
    reactionBadge = "ok"; reactionBadgeText = "normal";
    reactionStatus = String(results.reactionTime) + "ms";
  } else if (results.reactionTime >= 3000) {
    reactionBadge = "fl"; reactionBadgeText = "no response"; reactionStatus = "no response";
  } else {
    reactionBadge = "wn"; reactionBadgeText = "slow";
    reactionStatus = String(results.reactionTime) + "ms";
  }
}

void updateHeartrateWeb() {
  hrResult = String(results.heartrateValue) + " bpm";
  hrBadge = results.heartratePass ? "ok" : "fl";
  hrBadgeText = results.heartratePass ? "normal" : "elevated";
  hrStatus = String(results.heartrateValue) + " bpm";
}

void updateOverallWeb() {
  bool allDone = results.breathalyserDone && results.reactionDone && results.heartrateDone;
  int done = (results.breathalyserDone ? 1 : 0)
           + (results.reactionDone     ? 1 : 0)
           + (results.heartrateDone    ? 1 : 0);

  if (!allDone) {
    overallResult = "In progress";
    overallColor  = "#7ab8ff";
    overallSub    = String(done) + " of 3 tests complete";
    return;
  }

  int passed = (results.breathalyserPass ? 1 : 0)
             + (results.reactionPass     ? 1 : 0)
             + (results.heartratePass    ? 1 : 0);

  if (passed == 3) {
    overallResult = "All clear";     overallColor = "#4ab86a"; overallSub = "All 3 tests passed";
  } else if (passed == 2) {
    overallResult = "Caution";       overallColor = "#e0a030"; overallSub = "1 test failed - further assessment advised";
  } else {
    overallResult = "Do not drive";  overallColor = "#e04a4a"; overallSub = String(3 - passed) + " tests failed";
  }
}

void resetWebStrings() {
  alcoholResult  = "--"; alcoholBadge  = "p"; alcoholBadgeText  = "pending"; alcoholStatus  = "awaiting sample";
  reactionResult = "--"; reactionBadge = "p"; reactionBadgeText = "pending"; reactionStatus = "awaiting start";
  hrResult       = "--"; hrBadge       = "p"; hrBadgeText       = "pending"; hrStatus       = "awaiting sample";
  overallResult  = "Awaiting tests"; overallColor = "#7ab8ff"; overallSub = "Run tests on the device";
}


// ═══════════════════════════════════════════════════════════════════════════════
// BUTTON + AUDIO
// ═══════════════════════════════════════════════════════════════════════════════
bool buttonPressed(int pin) {
  if (digitalRead(pin) == LOW) {
    delay(30);
    if (digitalRead(pin) == LOW) {
      while (digitalRead(pin) == LOW) { delay(10); }
      return true;
    }
  }
  return false;
}

void playMelody(bool success) {
  int* melody    = success ? successMelody    : failMelody;
  int* durations = success ? successDurations : failDurations;
  for (int i = 0; i < 4; i++) {
    int d = 1000 / durations[i];
    tone(SPEAKER_PIN, melody[i], d);
    delay((int)(d * 1.30));
    noTone(SPEAKER_PIN);
  }
}

// Plays one full cycle of the waiting melody (non-blocking feel — caller loops).
void playWaitMelodyOnce() {
  for (int i = 0; i < WAIT_MELODY_NOTES; i++) {
    int d = 1000 / waitDurations[i];
    if (waitMelody[i] == 0) {
      noTone(SPEAKER_PIN);
    } else {
      tone(SPEAKER_PIN, waitMelody[i], d);
    }
    delay((int)(d * 1.20));
    noTone(SPEAKER_PIN);
  }
}


// ═══════════════════════════════════════════════════════════════════════════════
// MENU
// ═══════════════════════════════════════════════════════════════════════════════
int showMenu() {
  static int cursor = 0;
  const char* labels[MENU_ITEM_COUNT] = {
    "Breathalyser", "Reaction", "Heart Rate", "Results", "Show IP"
  };

  while (true) {
    handleWebClient();
    display.clearDisplay();
    display.setTextSize(1);
    display.setCursor(0, 0); display.println(F("= SOBRIETY SUITE ="));

    // Quick status bar
    display.setCursor(0, 10);
    display.print(F("Br:"));
    display.print(results.breathalyserDone ? (results.breathalyserPass ? F("Y") : F("N")) : F("-"));
    display.print(F(" Rx:"));
    display.print(results.reactionDone ? (results.reactionPass ? F("Y") : F("N")) : F("-"));
    display.print(F(" Hr:"));
    display.print(results.heartrateDone ? (results.heartratePass ? F("Y") : F("N")) : F("-"));

    for (int i = 0; i < MENU_ITEM_COUNT; i++) {
      int yPos = 20 + i * 8;
      if (i == cursor) {
        display.fillRect(0, yPos - 1, 128, 9, SSD1306_WHITE);
        display.setTextColor(SSD1306_BLACK);
      } else {
        display.setTextColor(SSD1306_WHITE);
      }
      display.setCursor(4, yPos);
      display.print(labels[i]);

      if (i < 3) {  // only show badge for the three tests
        bool done, pass;
        switch (i) {
          case 0: done = results.breathalyserDone; pass = results.breathalyserPass; break;
          case 1: done = results.reactionDone;     pass = results.reactionPass;     break;
          default:done = results.heartrateDone;    pass = results.heartratePass;    break;
        }
        if (done) { display.setCursor(98, yPos); display.print(pass ? F("[OK]") : F("[X] ")); }
      }
    }

    display.setTextColor(SSD1306_WHITE);
    display.display();

    if      (buttonPressed(BUTTON_UP))     cursor = (cursor - 1 + MENU_ITEM_COUNT) % MENU_ITEM_COUNT;
    else if (buttonPressed(BUTTON_DOWN))   cursor = (cursor + 1) % MENU_ITEM_COUNT;
    else if (buttonPressed(BUTTON_SELECT)) return cursor;

    delay(10);
  }
}


// ═══════════════════════════════════════════════════════════════════════════════
// DISPLAY HELPERS
// ═══════════════════════════════════════════════════════════════════════════════
void showWelcomeScreen() {
  display.clearDisplay();
  display.setTextSize(2); display.setCursor(10, 5);  display.println(F("SOBRIETY"));
  display.setCursor(25, 25);                          display.println(F("SUITE"));
  display.setTextSize(1); display.setCursor(0, 50);   display.println(F("UP/DOWN + SELECT"));
  display.display();
}

void showIPScreen() {
  display.clearDisplay();
  display.setTextSize(1); display.setCursor(0, 0);
  display.println(F("WEB INTERFACE"));
  display.println(F("WiFi: SobrietySuite"));
  display.print(F("Pass: ")); display.println(apPass);
  display.println(F("Open in browser:"));
  display.println(F("192.168.4.1"));
  display.println();
  display.println(F("SELECT = back"));
  display.display();
}

void oledBoot(const char* msg) {
  display.clearDisplay();
  display.setTextSize(2); display.setCursor(5, 8);   display.println(F("SOBRIETY"));
  display.setCursor(20, 28);                          display.println(F("SUITE"));
  display.setTextSize(1); display.setCursor(0, 52);   display.println(msg);
  display.display();
}

void displayError(const char* msg) {
  display.clearDisplay();
  display.setTextSize(1); display.setCursor(0, 0);
  display.println(F("ERROR:")); display.println(); display.println(msg);
  display.display();
}


// ═══════════════════════════════════════════════════════════════════════════════
// TEST: BREATHALYSER
//
// Flow:
//   1. Instruction screen — tells user to wait for GO then blow for 2 seconds.
//   2. Short countdown (3 s) then large "GO!" prompt.
//   3. 30 s settling buffer with animated dots + waiting melody on speaker.
//   4. 10 averaged ADC readings taken.
//   5. BAC % computed and result shown.
//
// *** CALIBRATION CURVE *** is on the line containing:
//       bac = 4e-8f * raw*raw*raw ...
// (search "CALIBRATION CURVE" to jump there)
// ═══════════════════════════════════════════════════════════════════════════════
bool runBreathalyserTest() {

  // ── Step 1: Instructions ────────────────────────────────────────────────────
  display.clearDisplay();
  display.setTextSize(1); display.setCursor(0, 0);
  display.println(F("BREATHALYSER"));
  display.println(F("------------"));
  display.println();
  display.println(F("When GO appears:"));
  display.println(F("blow steadily into"));
  display.println(F("the sensor for 2s."));
  display.println();
  display.println(F("SELECT = ready"));
  display.display();

  // Wait for SELECT before starting the countdown
  while (!buttonPressed(BUTTON_SELECT)) {
    handleWebClient();
    delay(10);
  }

  // ── Step 2: Countdown then GO ───────────────────────────────────────────────
  for (int c = 3; c >= 1; c--) {
    display.clearDisplay();
    display.setTextSize(1); display.setCursor(0, 0);
    display.println(F("BREATHALYSER"));
    display.println(F("------------"));
    display.println();
    display.setTextSize(2); display.setCursor(52, 22);
    display.println(c);
    display.display();
    delay(1000);
  }

  display.clearDisplay();
  display.setTextSize(3); display.setCursor(30, 18);
  display.println(F("GO!"));
  display.setTextSize(1); display.setCursor(10, 50);
  display.println(F("Blow for 2 seconds"));
  display.display();

  delay(2000);  // user blows for ~2 seconds

  // ── Step 3: 30 s settling buffer with melody ────────────────────────────────
  const unsigned long BUFFER_MS = 30000UL;
  unsigned long bufStart = millis();
  const char* dots[] = { "   ", ".  ", ".. ", "..." };
  int melodyNote = 0;         // tracks position within the waiting melody
  unsigned long lastNoteAt = 0;

  while (millis() - bufStart < BUFFER_MS) {
    handleWebClient();

    unsigned long elapsed  = millis() - bufStart;
    int secsLeft  = (BUFFER_MS - elapsed) / 1000;
    int barWidth  = map(elapsed, 0, BUFFER_MS, 0, 128);
    int dotFrame  = (elapsed / 500) % 4;

    display.clearDisplay();
    display.setTextSize(1); display.setCursor(0, 0);
    display.println(F("BREATHALYSER"));
    display.println(F("------------"));
    display.println();
    display.println(F("Processing result"));
    display.setCursor(0, 32); display.print(dots[dotFrame]);
    display.setCursor(0, 46);
    display.print(F("Ready in: ")); display.print(secsLeft); display.println(F("s"));
    display.fillRect(0, 56, barWidth, 7, SSD1306_WHITE);
    display.drawRect(0, 56, 128, 7, SSD1306_WHITE);
    display.display();

    // Play the next note of the waiting melody when its duration has elapsed
    int noteDuration = 1000 / waitDurations[melodyNote];
    if (millis() - lastNoteAt >= (unsigned long)(noteDuration * 1.20)) {
      if (waitMelody[melodyNote] == 0) {
        noTone(SPEAKER_PIN);
      } else {
        tone(SPEAKER_PIN, waitMelody[melodyNote], noteDuration);
      }
      lastNoteAt = millis();
      melodyNote = (melodyNote + 1) % WAIT_MELODY_NOTES;
    }

    delay(50);
  }
  noTone(SPEAKER_PIN);

  // ── Step 4: Take 10 averaged readings ──────────────────────────────────────
  display.clearDisplay();
  display.setTextSize(1); display.setCursor(0, 0);
  display.println(F("BREATHALYSER"));
  display.println(F("------------"));
  display.println(F("Taking reading..."));
  display.display();

  long sum = 0;
  const int numReadings = 10;
  for (int i = 0; i < numReadings; i++) {
    sum += analogRead(MQ3_PIN);
    delay(100);
    display.fillRect(0, 40, 128, 10, SSD1306_BLACK);
    display.setCursor(0, 40);
    display.print(F("Reading: "));
    display.print(i + 1); display.print(F("/")); display.print(numReadings);
    display.display();
  }

  // ── Step 5: Compute BAC and show result ─────────────────────────────────────
  float raw = sum / (float)numReadings;

  // *** CALIBRATION CURVE ***  (polynomial fit mapping raw ADC → BAC %)
  float bac = 4e-8f * raw*raw*raw - 8e-5f * raw*raw + 0.0537f * raw - 12.557f;
  if (bac < 0.0f) bac = 0.0f;   // clamp: sensor reads low before fully warmed up
  results.breathalyserValue = bac;

  display.clearDisplay();
  display.setTextSize(1); display.setCursor(0, 0);
  display.println(F("BREATHALYSER"));
  display.println(F("------------"));
  display.println();
  display.print(F("BAC: ")); display.print(bac, 3); display.println(F("%"));
  display.println();

  bool passed = false;
  if (bac < BAC_WARN_THRESHOLD) {
    display.setTextSize(2); display.println(F("PASS"));
    display.setTextSize(1); display.println(F("Sober"));
    passed = true;
  } else if (bac < BAC_FAIL_THRESHOLD) {
    display.setTextSize(2); display.println(F("WARN"));
    display.setTextSize(1); display.println(F("Borderline"));
  } else {
    display.setTextSize(2); display.println(F("FAIL"));
    display.setTextSize(1); display.println(F("Intoxicated"));
  }

  display.display();
  return passed;
}


// ═══════════════════════════════════════════════════════════════════════════════
// TEST: REACTION TIME
// ═══════════════════════════════════════════════════════════════════════════════
bool runReactionTest() {
  display.clearDisplay();
  display.setTextSize(1); display.setCursor(0, 0);
  display.println(F("REACTION TEST"));
  display.println(F("-------------"));
  display.println();
  display.println(F("Press SELECT when"));
  display.println(F("you see GO!"));
  display.println();
  display.println(F("Get ready..."));
  display.display();

  delay(2000);
  delay(random(1000, 3000));

  display.clearDisplay();
  display.setTextSize(3); display.setCursor(30, 20);
  display.println(F("GO!"));
  display.display();

  unsigned long startTime = millis();
  while (digitalRead(BUTTON_SELECT) == LOW)  { delay(10); }
  while (digitalRead(BUTTON_SELECT) == HIGH) {
    if (millis() - startTime > 3000) { results.reactionTime = 3000; break; }
  }
  results.reactionTime = millis() - startTime;
  delay(50);
  while (digitalRead(BUTTON_SELECT) == LOW) { delay(10); }

  display.clearDisplay();
  display.setTextSize(1); display.setCursor(0, 0);
  display.println(F("REACTION TEST"));
  display.println(F("-------------"));
  display.println();
  display.print(F("Time: ")); display.print(results.reactionTime); display.println(F(" ms"));
  display.println();

  bool passed = results.reactionTime <= REACTION_TIME_LIMIT;
  display.setTextSize(2); display.println(passed ? F("PASS") : F("FAIL"));
  display.setTextSize(1); display.println(passed ? F("Quick!") : F("Too slow"));
  display.display();
  return passed;
}


// ═══════════════════════════════════════════════════════════════════════════════
// TEST: HEART RATE
// Samples for HR_SAMPLE_DURATION ms, computes average BPM.
// PASS if average BPM <= HR_FAIL_THRESHOLD.
// ═══════════════════════════════════════════════════════════════════════════════
bool runHeartrateTest() {
  display.clearDisplay();
  display.setTextSize(1); display.setCursor(0, 0);
  display.println(F("HEART RATE TEST"));
  display.println(F("---------------"));
  display.println();
  display.println(F("Place finger on"));
  display.println(F("the sensor and"));
  display.println(F("hold still..."));
  display.display();

  delay(3000);

  unsigned long testStart = millis();
  long bpmSum = 0;
  int  validReadings = 0;

  while (millis() - testStart < HR_SAMPLE_DURATION) {
    handleWebClient();

    hrSensor.getHeartbeatSPO2();
    int bpm = hrSensor._sHeartbeatSPO2.Heartbeat;

    if (bpm > 30 && bpm < 250) { bpmSum += bpm; validReadings++; }

    int avgBPM = (validReadings > 0) ? (int)(bpmSum / validReadings) : 0;
    unsigned long elapsed = millis() - testStart;
    int secsLeft = (HR_SAMPLE_DURATION - elapsed) / 1000;

    display.clearDisplay();
    display.setTextSize(1); display.setCursor(0, 0);
    display.println(F("HEART RATE TEST"));
    display.println(F("---------------"));
    display.println();

    if (validReadings == 0) {
      display.println(F("Detecting..."));
      display.println(F("Keep finger still"));
    } else {
      display.print(F("BPM: "));
      display.setTextSize(2); display.println(bpm > 30 ? bpm : avgBPM);
      display.setTextSize(1);
      display.print(F("Avg: ")); display.print(avgBPM); display.println(F(" bpm"));
    }

    display.setCursor(0, 48);
    display.print(F("Left: ")); display.print(secsLeft); display.println(F("s"));
    int barWidth = map(elapsed, 0, HR_SAMPLE_DURATION, 0, 128);
    display.fillRect(0, 56, barWidth, 7, SSD1306_WHITE);
    display.drawRect(0, 56, 128, 7, SSD1306_WHITE);
    display.display();

    delay(100);
  }

  int avgBPM = (validReadings > 0) ? (int)(bpmSum / validReadings) : 0;
  results.heartrateValue = avgBPM;
  bool passed = (validReadings > 0) && (avgBPM <= HR_FAIL_THRESHOLD);

  display.clearDisplay();
  display.setTextSize(1); display.setCursor(0, 0);
  display.println(F("HEART RATE TEST"));
  display.println(F("---------------"));
  display.println();

  if (validReadings == 0) {
    display.println(F("No reading."));
    display.println(F("Check sensor."));
  } else {
    display.print(F("Avg: ")); display.print(avgBPM); display.println(F(" bpm"));
    display.println();
    display.setTextSize(2); display.println(passed ? F("PASS") : F("FAIL"));
    display.setTextSize(1); display.println(passed ? F("Normal range") : F("HR elevated"));
  }

  display.display();
  return passed;
}


// ═══════════════════════════════════════════════════════════════════════════════
// FINAL RESULTS SCREEN
// ═══════════════════════════════════════════════════════════════════════════════
void showFinalResults() {
  display.clearDisplay();
  display.setTextSize(1); display.setCursor(0, 0);
  display.println(F("== FINAL RESULTS =="));
  display.print(F("Breath: "));
  display.println(results.breathalyserDone ? (results.breathalyserPass ? F("PASS") : F("FAIL")) : F("--"));
  display.print(F("React:  "));
  display.println(results.reactionDone     ? (results.reactionPass     ? F("PASS") : F("FAIL")) : F("--"));
  display.print(F("Heart:  "));
  display.println(results.heartrateDone    ? (results.heartratePass    ? F("PASS") : F("FAIL")) : F("--"));

  bool allDone = results.breathalyserDone && results.reactionDone && results.heartrateDone;
  if (allDone) {
    int passed = (results.breathalyserPass ? 1 : 0)
               + (results.reactionPass     ? 1 : 0)
               + (results.heartratePass    ? 1 : 0);
    display.println();
    display.setTextSize(2);
    display.println(passed == 3 ? F("SOBER") : F("IMPAIRED"));
    playMelody(passed == 3);
  } else {
    display.println(); display.println(F("Not all done yet"));
  }

  display.setTextSize(1); display.println(F("SELECT = restart"));
  display.display();
}


// ═══════════════════════════════════════════════════════════════════════════════
// WEB SERVER
// ═══════════════════════════════════════════════════════════════════════════════
void handleWebClient() {
  WiFiClient client = server.available();
  if (!client) return;

  String request = "";
  String currentLine = "";

  while (client.connected()) {
    if (client.available()) {
      char c = client.read();
      request += c;

      if (c == '\n') {
        if (currentLine.length() == 0) {

          if (request.indexOf("GET /data") >= 0) {
            client.println("HTTP/1.1 200 OK");
            client.println("Content-type:application/json");
            client.println("Access-Control-Allow-Origin: *");
            client.println("Connection: close");
            client.println();
            client.print("{");
            client.print("\"alcoholResult\":\"");     client.print(alcoholResult);     client.print("\",");
            client.print("\"alcoholBadge\":\"");      client.print(alcoholBadge);      client.print("\",");
            client.print("\"alcoholBadgeText\":\"");  client.print(alcoholBadgeText);  client.print("\",");
            client.print("\"alcoholStatus\":\"");     client.print(alcoholStatus);     client.print("\",");
            client.print("\"reactionResult\":\"");    client.print(reactionResult);    client.print("\",");
            client.print("\"reactionBadge\":\"");     client.print(reactionBadge);     client.print("\",");
            client.print("\"reactionBadgeText\":\""); client.print(reactionBadgeText); client.print("\",");
            client.print("\"reactionStatus\":\"");    client.print(reactionStatus);    client.print("\",");
            client.print("\"hrResult\":\"");          client.print(hrResult);          client.print("\",");
            client.print("\"hrBadge\":\"");           client.print(hrBadge);           client.print("\",");
            client.print("\"hrBadgeText\":\"");       client.print(hrBadgeText);       client.print("\",");
            client.print("\"hrStatus\":\"");          client.print(hrStatus);          client.print("\",");
            client.print("\"overallResult\":\"");     client.print(overallResult);     client.print("\",");
            client.print("\"overallColor\":\"");      client.print(overallColor);      client.print("\",");
            client.print("\"overallSub\":\"");        client.print(overallSub);        client.print("\"");
            client.println("}");
            client.stop();
            return;
          }

          sendWebPage(client);
          break;
        } else {
          currentLine = "";
        }
      } else if (c != '\r') {
        currentLine += c;
      }
    }
  }
  client.stop();
}

void sendWebPage(WiFiClient client) {
  client.println("HTTP/1.1 200 OK");
  client.println("Content-type:text/html");
  client.println("Connection: close");
  client.println();

  client.println("<!DOCTYPE html><html><head>");
  client.println("<meta charset='utf-8'>");
  client.println("<meta name='viewport' content='width=device-width,initial-scale=1'>");
  client.println("<title>Sobriety Suite</title>");

  client.println("<script>");
  client.println("function setB(id,cls,txt){var e=document.getElementById(id);e.className='badge '+cls;e.textContent=txt;}");
  client.println("function refresh(){");
  client.println(" fetch('/data').then(r=>r.json()).then(d=>{");
  client.println("  document.getElementById('st-alc').textContent=d.alcoholStatus;");
  client.println("  document.getElementById('st-rea').textContent=d.reactionStatus;");
  client.println("  document.getElementById('st-hr').textContent=d.hrStatus;");
  client.println("  setB('bb-alc',d.alcoholBadge,d.alcoholBadge==='p'?'--':d.alcoholResult+' / '+d.alcoholBadgeText);");
  client.println("  setB('bb-rea',d.reactionBadge,d.reactionBadge==='p'?'--':d.reactionResult+' / '+d.reactionBadgeText);");
  client.println("  setB('bb-hr',d.hrBadge,d.hrBadge==='p'?'--':d.hrResult+' / '+d.hrBadgeText);");
  client.println("  var vd=document.getElementById('verdict');");
  client.println("  var vv=document.getElementById('vv');");
  client.println("  var vs=document.getElementById('vs');");
  client.println("  var alcD=d.alcoholBadge!=='p';var reaD=d.reactionBadge!=='p';var hrD=d.hrBadge!=='p';");
  client.println("  var done=alcD&&reaD&&hrD;");
  client.println("  var cnt=(alcD?1:0)+(reaD?1:0)+(hrD?1:0);");
  client.println("  if(cnt===0){vv.textContent='Awaiting tests';vs.textContent='Run all three tests on the device.';vd.className='verdict';return;}");
  client.println("  if(!done){vv.textContent='In progress';vs.textContent=cnt+' of 3 tests complete.';vd.className='verdict';return;}");
  client.println("  var alcP=d.alcoholBadge==='ok';var reaP=d.reactionBadge==='ok';var hrP=d.hrBadge==='ok';");
  client.println("  var failed=(alcP?0:1)+(reaP?0:1)+(hrP?0:1);");
  client.println("  if(failed===0){vd.className='verdict clear';vv.textContent='All clear';vs.textContent='No significant indicators of impairment.';}");
  client.println("  else if(failed===1){vd.className='verdict caution';vv.textContent='Caution';vs.textContent='One indicator elevated. Retest before driving.';}");
  client.println("  else{vd.className='verdict fail';vv.textContent='Do not drive';vs.textContent='Multiple indicators suggest impairment.';}");
  client.println(" }).catch(function(){});");
  client.println("}");
  client.println("setInterval(refresh,3000);window.onload=refresh;");
  client.println("</script>");

  client.println("<style>");
  client.println("*{box-sizing:border-box;margin:0;padding:0}");
  client.println("body{font-family:sans-serif;background:#f5f5f4;min-height:100vh}");
  client.println(".hdr{padding:20px 20px 0;display:flex;align-items:flex-start;justify-content:space-between}");
  client.println(".title{font-size:24px;font-weight:600;color:#1c1917;letter-spacing:-.02em;line-height:1.1}");
  client.println(".sub{font-size:11px;color:#78716c;margin-top:4px;letter-spacing:.04em}");
  client.println(".tag{background:#e7e5e4;border-radius:6px;padding:5px 10px;font-size:11px;color:#57534e;display:flex;align-items:center;gap:5px;flex-shrink:0}");
  client.println(".tagdot{width:4px;height:4px;border-radius:50%;background:#16a34a}");
  client.println(".body{padding:20px}");
  client.println(".list{display:flex;flex-direction:column;gap:2px;margin-bottom:18px}");
  client.println(".item{display:flex;align-items:center;justify-content:space-between;padding:12px 14px;background:#ffffff;border-radius:10px;gap:8px;border:1px solid #e7e5e4}");
  client.println(".ileft{display:flex;align-items:center;gap:12px}");
  client.println(".iicon{width:32px;height:32px;border-radius:8px;background:#f5f5f4;border:1px solid #e7e5e4;display:flex;align-items:center;justify-content:center;font-size:10px;font-weight:600;color:#78716c;flex-shrink:0;letter-spacing:-.02em}");
  client.println(".iname{font-size:13px;font-weight:500;color:#1c1917}");
  client.println(".ist{font-size:10px;color:#a8a29e;margin-top:1px;font-family:monospace}");
  client.println(".badge{padding:4px 9px;border-radius:6px;font-size:11px;font-weight:500;white-space:nowrap}");
  client.println(".p{background:#f5f5f4;color:#a8a29e;border:1px solid #e7e5e4}");
  client.println(".ok{background:#dcfce7;color:#15803d}");
  client.println(".wn{background:#ffedd5;color:#c2410c}");
  client.println(".fl{background:#fee2e2;color:#dc2626}");
  client.println(".sep{height:1px;background:#e7e5e4;margin:16px 0}");
  client.println(".vlabel{font-size:10px;text-transform:uppercase;letter-spacing:.1em;color:#a8a29e;margin-bottom:12px}");
  client.println(".verdict{border-radius:12px;padding:16px 18px;margin-bottom:10px;background:#ffffff;border:1px solid #e7e5e4}");
  client.println(".verdict.clear{background:#dcfce7;border-color:#bbf7d0}.verdict.caution{background:#ffedd5;border-color:#fed7aa}.verdict.fail{background:#fee2e2;border-color:#fecaca}");
  client.println("#vv{font-size:19px;font-weight:600;color:#1c1917;letter-spacing:-.01em}");
  client.println("#vs{font-size:12px;color:#78716c;margin-top:5px;line-height:1.5}");
  client.println(".verdict.clear #vv{color:#15803d}.verdict.caution #vv{color:#c2410c}.verdict.fail #vv{color:#dc2626}");
  client.println(".verdict.clear #vs{color:#166534}.verdict.caution #vs{color:#9a3412}.verdict.fail #vs{color:#991b1b}");
  client.println(".note{font-size:10px;color:#a8a29e;text-align:center;margin-top:12px}");
  client.println("</style></head><body>");

  client.println("<div class='hdr'>");
  client.println("<div><div class='title'>Sobriety<br>Suite</div><div class='sub'>Assessment results</div></div>");
  client.println("<div class='tag'><div class='tagdot'></div>device online</div>");
  client.println("</div>");

  client.println("<div class='body'><div class='list'>");

  client.println("<div class='item'><div class='ileft'><div class='iicon'>BRE</div>");
  client.println("<div><div class='iname'>Breathalyser</div>");
  client.print("<div class='ist' id='st-alc'>"); client.print(alcoholStatus); client.println("</div></div></div>");
  client.print("<span class='badge "); client.print(alcoholBadge); client.print("' id='bb-alc'>");
  client.print(alcoholBadge == "p" ? "--" : alcoholResult + " / " + alcoholBadgeText);
  client.println("</span></div>");

  client.println("<div class='item'><div class='ileft'><div class='iicon'>REA</div>");
  client.println("<div><div class='iname'>Reaction time</div>");
  client.print("<div class='ist' id='st-rea'>"); client.print(reactionStatus); client.println("</div></div></div>");
  client.print("<span class='badge "); client.print(reactionBadge); client.print("' id='bb-rea'>");
  client.print(reactionBadge == "p" ? "--" : reactionResult + " / " + reactionBadgeText);
  client.println("</span></div>");

  client.println("<div class='item'><div class='ileft'><div class='iicon'>HR</div>");
  client.println("<div><div class='iname'>Heart rate</div>");
  client.print("<div class='ist' id='st-hr'>"); client.print(hrStatus); client.println("</div></div></div>");
  client.print("<span class='badge "); client.print(hrBadge); client.print("' id='bb-hr'>");
  client.print(hrBadge == "p" ? "--" : hrResult + " / " + hrBadgeText);
  client.println("</span></div>");

  client.println("</div>");
  client.println("<div class='sep'></div>");
  client.println("<div class='vlabel'>Overall verdict</div>");
  client.println("<div class='verdict' id='verdict'>");
  client.println("<div id='vv'>Awaiting tests</div>");
  client.println("<div id='vs'>Run all three tests on the device.</div>");
  client.println("</div>");
  client.println("<p class='note'>Updates every 3s &bull; WiFi: SobrietySuite &bull; 192.168.4.1</p>");
  client.println("</div></body></html>");
  client.println();
}
