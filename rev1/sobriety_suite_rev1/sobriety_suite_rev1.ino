/*
  Sobriety Suite v0.6
  Arduino Nano 33 IoT

  Changes from v0.5:
  - 10-minute sensor warmup countdown after boot (SELECT to skip).
  - Breathalyser now outputs BAC % using calibration curve:
      BAC = 4e-8*x^3 - 8e-5*x^2 + 0.0537*x - 12.557
    Warn threshold: 0.02% / Fail threshold: 0.05% (EU legal limit).

  Hardware:
    MQ3 gas sensor      A0
    OLED SSD1306 SPI    MOSI:11  CLK:13  DC:6  CS:7  RST:8
    Button UP           D3
    Button DOWN         D4
    Button SELECT       D15
    Speaker             D2
    MAX30102 HR sensor  SDA/SCL (I2C)

  Libraries (install via Library Manager):
    WiFiNINA, Adafruit SSD1306, Adafruit GFX,
    Arduino_LSM6DS3, DFRobot_BloodOxygen_S
*/

#include <Wire.h>
#include <SPI.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>
#include <Arduino_LSM6DS3.h>
#include <WiFiNINA.h>
#include "pitches.h"
#include <avr/dtostrf.h>
// Suppress the library's verbose debug output on Serial
#undef ENABLE_DBG
#include "DFRobot_BloodOxygen_S.h"

// ── OLED pins ────────────────────────────────────────────────────────────────
#define OLED_MOSI    11
#define OLED_CLK     13
#define OLED_DC       6
#define OLED_CS       7
#define OLED_RESET    8

// ── Other pins ───────────────────────────────────────────────────────────────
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

// ── WiFi Access Point ────────────────────────────────────────────────────────
// The Arduino creates THIS network — just connect your phone to it.
char apSSID[] = "SobrietySuite";
char apPass[] = "CHANGE_ME_PASSWORD";  // set your own (8+ characters)
WiFiServer server(80);

// ── Heart rate sensor (DFRobot SEN0344 / MAX30102 via I2C) ───────────────────
// Default I2C address for DFRobot_BloodOxygen_S_I2C is 0x57.
// Data is read from sensor._sHeartbeatSPO2.Heartbeat after getHeartbeatSPO2().
DFRobot_BloodOxygen_S_I2C hrSensor(&Wire, 0x57);
#define HR_FAIL_THRESHOLD  130    // BPM — above this = FAIL
#define HR_SAMPLE_DURATION 30000  // 30 s measurement window

// ── Test thresholds ───────────────────────────────────────────────────────────
// BAC thresholds in % — legal drink-drive limit in most of Europe is 0.05%
#define BAC_WARN_THRESHOLD  0.02f   // borderline — show warning
#define BAC_FAIL_THRESHOLD  0.05f   // over limit — fail
#define REACTION_TIME_LIMIT 500
#define BALANCE_THRESHOLD   15.0
#define BALANCE_DURATION    5000
#define BALANCE_TIMEOUT     15000

// ── Menu ──────────────────────────────────────────────────────────────────────
#define MENU_BREATHALYSER  0
#define MENU_REACTION      1
#define MENU_BALANCE       2
#define MENU_HEARTRATE     3
#define MENU_VIEW_RESULTS  4
#define MENU_SHOW_IP       5
#define MENU_ITEM_COUNT    6

// ── Results struct ────────────────────────────────────────────────────────────
struct TestResults {
  bool breathalyserDone, breathalyserPass;
  float breathalyserValue;  // BAC % computed from raw MQ3 reading
  bool reactionDone, reactionPass;
  unsigned long reactionTime;
  bool balanceDone, balancePass;
  bool heartrateDone, heartratePass;
  int  heartrateValue;  // peak BPM recorded
};
TestResults results;

// ── Web strings (updated after each test) ────────────────────────────────────
String alcoholResult = "--";
String alcoholBadge = "p", alcoholBadgeText = "pending", alcoholStatus = "awaiting sample";

String reactionResult = "--";
String reactionBadge = "p", reactionBadgeText = "pending", reactionStatus = "awaiting start";

String balanceResult = "--";
String balanceBadge = "p", balanceBadgeText = "pending", balanceStatus = "awaiting start";

String hrResult = "--";
String hrBadge = "p", hrBadgeText = "pending", hrStatus = "awaiting sample";

String overallResult = "Awaiting tests";
String overallColor  = "#7ab8ff";
String overallSub    = "Run tests on the device";

// ── Melodies ─────────────────────────────────────────────────────────────────
int successMelody[]    = { NOTE_C5, NOTE_E5, NOTE_G5, NOTE_C6 };
int successDurations[] = { 8, 8, 8, 4 };
int failMelody[]       = { NOTE_C5, NOTE_G4, NOTE_E4, NOTE_C4 };
int failDurations[]    = { 8, 8, 8, 4 };


// ═══════════════════════════════════════════════════════════════════════════════
// SETUP
// ═══════════════════════════════════════════════════════════════════════════════
void setup() {
  Serial.begin(9600);

  pinMode(BUTTON_UP,     INPUT_PULLUP);
  pinMode(BUTTON_DOWN,   INPUT_PULLUP);
  pinMode(BUTTON_SELECT, INPUT_PULLUP);
  pinMode(SPEAKER_PIN,   OUTPUT);

  if (!display.begin(SSD1306_SWITCHCAPVCC)) { while (true); }
  display.setTextColor(SSD1306_WHITE);

  if (!IMU.begin()) { displayError("IMU Error!"); while (true); }

  // MAX30102 — begin() returns false if sensor not found
  while (!hrSensor.begin()) {
    displayError("HR sensor err");
    delay(1000);
  }
  hrSensor.sensorStartCollect();

  memset(&results, 0, sizeof(results));

  // ── Start Access Point ──
  oledBoot("Starting hotspot...");

  if (WiFi.status() == WL_NO_MODULE) { displayError("No WiFi module!"); while (true); }

  // beginAP creates the hotspot; the IP will be 192.168.4.1
  if (WiFi.beginAP(apSSID, apPass) != WL_AP_LISTENING) {
    displayError("AP failed!");
    while (true);
  }

  delay(2000);  // let the AP settle
  server.begin();

  Serial.print("AP ready: http://"); Serial.println(WiFi.localIP());

  showWelcomeScreen();
  delay(1500);
  showWarmupCountdown();
}


// ── Sensor warmup countdown (10 min, skippable with SELECT) ──────────────────
void showWarmupCountdown() {
  const unsigned long WARMUP_MS = 600000UL;  // 10 minutes
  unsigned long start = millis();

  while (millis() - start < WARMUP_MS) {
    handleWebClient();

    if (buttonPressed(BUTTON_SELECT)) return;  // user skipped

    unsigned long remaining = WARMUP_MS - (millis() - start);
    int minsLeft = remaining / 60000;
    int secsLeft = (remaining % 60000) / 1000;

    // Progress bar width
    int barWidth = map(millis() - start, 0, WARMUP_MS, 0, 128);

    display.clearDisplay();
    display.setTextSize(1); display.setCursor(0, 0);
    display.println(F("WARMING UP SENSOR"));
    display.println(F("-----------------"));
    display.println();

    // Large countdown MM:SS
    display.setTextSize(2); display.setCursor(24, 22);
    if (minsLeft < 10) display.print(F("0"));
    display.print(minsLeft);
    display.print(F(":"));
    if (secsLeft < 10) display.print(F("0"));
    display.println(secsLeft);

    display.setTextSize(1); display.setCursor(0, 46);
    display.println(F("SELECT to skip"));

    display.fillRect(0, 56, barWidth, 7, SSD1306_WHITE);
    display.drawRect(0, 56, 128, 7, SSD1306_WHITE);
    display.display();

    delay(250);  // update ~4x/sec, still responsive to button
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

    case MENU_BALANCE:
      results.balanceDone = true;
      results.balancePass = runBalanceTest();
      updateBalanceWeb();
      updateOverallWeb();
      playMelody(results.balancePass);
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
      while (!buttonPressed(BUTTON_SELECT)) {
        handleWebClient();
        delay(10);
      }
      memset(&results, 0, sizeof(results));
      resetWebStrings();
      showWelcomeScreen();
      delay(1500);
      break;

    case MENU_SHOW_IP:
      showIPScreen();
      while (!buttonPressed(BUTTON_SELECT)) {
        handleWebClient();
        delay(10);
      }
      break;
  }
}


// ═══════════════════════════════════════════════════════════════════════════════
// WEB STRING UPDATERS
// ═══════════════════════════════════════════════════════════════════════════════
void updateBreathalyserWeb() {
  // Format BAC to 3 decimal places e.g. "0.032%"
  char bacStr[10];
  dtostrf(results.breathalyserValue, 5, 3, bacStr);
  alcoholResult = String(bacStr) + "%";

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

void updateBalanceWeb() {
  if (results.balancePass) {
    balanceResult = "stable";
    balanceBadge = "ok"; balanceBadgeText = "stable"; balanceStatus = "stable";
  } else {
    balanceResult = "unstable";
    balanceBadge = "fl"; balanceBadgeText = "unstable"; balanceStatus = "unstable";
  }
}

void updateHeartrateWeb() {
  hrResult = String(results.heartrateValue) + " bpm";
  if (results.heartratePass) {
    hrBadge = "ok"; hrBadgeText = "normal";
    hrStatus = String(results.heartrateValue) + " bpm";
  } else {
    hrBadge = "fl"; hrBadgeText = "elevated";
    hrStatus = String(results.heartrateValue) + " bpm";
  }
}

void updateOverallWeb() {
  bool allDone = results.breathalyserDone && results.reactionDone
              && results.balanceDone      && results.heartrateDone;

  int done = (results.breathalyserDone ? 1 : 0)
           + (results.reactionDone     ? 1 : 0)
           + (results.balanceDone      ? 1 : 0)
           + (results.heartrateDone    ? 1 : 0);

  if (!allDone) {
    overallResult = "In progress";
    overallColor  = "#7ab8ff";
    overallSub    = String(done) + " of 4 tests complete";
    return;
  }

  int passed = (results.breathalyserPass ? 1 : 0)
             + (results.reactionPass     ? 1 : 0)
             + (results.balancePass      ? 1 : 0)
             + (results.heartratePass    ? 1 : 0);

  if (passed == 4) {
    overallResult = "All clear";      overallColor = "#4ab86a";
    overallSub    = "All 4 tests passed";
  } else if (passed == 3) {
    overallResult = "Caution";        overallColor = "#e0a030";
    overallSub    = "1 test failed - further assessment advised";
  } else {
    overallResult = "Do not drive";   overallColor = "#e04a4a";
    overallSub    = String(4 - passed) + " tests failed";
  }
}

void resetWebStrings() {
  alcoholResult = "--"; alcoholBadge = "p"; alcoholBadgeText = "pending"; alcoholStatus = "awaiting sample";
  reactionResult= "--"; reactionBadge= "p"; reactionBadgeText= "pending"; reactionStatus= "awaiting start";
  balanceResult = "--"; balanceBadge = "p"; balanceBadgeText = "pending"; balanceStatus = "awaiting start";
  hrResult      = "--"; hrBadge      = "p"; hrBadgeText      = "pending"; hrStatus      = "awaiting sample";
  overallResult = "Awaiting tests"; overallColor = "#7ab8ff";
  overallSub    = "Run tests on the device";
}


// ═══════════════════════════════════════════════════════════════════════════════
// BUTTON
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


// ═══════════════════════════════════════════════════════════════════════════════
// MENU
// ═══════════════════════════════════════════════════════════════════════════════
int showMenu() {
  static int cursor = 0;
  // Max 13 chars each so the [OK]/[X] badge at col 92 doesn't wrap
  const char* labels[MENU_ITEM_COUNT] = {
    "Breathalyser",
    "Reaction",
    "Balance",
    "Heart Rate",
    "Results",
    "Show IP"
  };

  while (true) {
    handleWebClient();

    display.clearDisplay();
    display.setTextSize(1);

    // Title (21 chars max)
    display.setCursor(0, 0);
    display.println(F("= SOBRIETY SUITE ="));

    // Compact status bar — abbreviated to avoid wrapping
    display.setCursor(0, 10);
    display.print(F("Br:"));
    display.print(results.breathalyserDone ? (results.breathalyserPass ? F("Y") : F("N")) : F("-"));
    display.print(F(" Rx:"));
    display.print(results.reactionDone ? (results.reactionPass ? F("Y") : F("N")) : F("-"));
    display.print(F(" Bl:"));
    display.print(results.balanceDone ? (results.balancePass ? F("Y") : F("N")) : F("-"));
    display.print(F(" Hr:"));
    display.print(results.heartrateDone ? (results.heartratePass ? F("Y") : F("N")) : F("-"));

    // 6 items, 8px each, starting at y=20 → max y = 20+5*8 = 60 ✓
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

      // Show result badge for the four tests (not Results / Show IP)
      if (i < 4) {
        bool done, pass;
        switch (i) {
          case 0: done = results.breathalyserDone; pass = results.breathalyserPass; break;
          case 1: done = results.reactionDone;     pass = results.reactionPass;     break;
          case 2: done = results.balanceDone;       pass = results.balancePass;      break;
          default:done = results.heartrateDone;    pass = results.heartratePass;    break;
        }
        if (done) {
          display.setCursor(98, yPos);
          display.print(pass ? F("[OK]") : F("[X] "));
        }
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
// WELCOME / IP SCREENS
// ═══════════════════════════════════════════════════════════════════════════════
void showWelcomeScreen() {
  display.clearDisplay();
  display.setTextSize(2); display.setCursor(10, 5);
  display.println(F("SOBRIETY"));
  display.setCursor(25, 25); display.println(F("SUITE"));
  display.setTextSize(1); display.setCursor(0, 50);
  display.println(F("UP/DOWN + SELECT"));
  display.display();
}

void showIPScreen() {
  display.clearDisplay();
  display.setTextSize(1);
  display.setCursor(0, 0);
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
  display.setTextSize(2); display.setCursor(5, 8);
  display.println(F("SOBRIETY"));
  display.setCursor(20, 28); display.println(F("SUITE"));
  display.setTextSize(1); display.setCursor(0, 52);
  display.println(msg);
  display.display();
}

void displayError(const char* msg) {
  display.clearDisplay();
  display.setTextSize(1); display.setCursor(0, 0);
  display.println(F("ERROR:"));
  display.println();
  display.println(msg);
  display.display();
}


// ═══════════════════════════════════════════════════════════════════════════════
// TEST: BREATHALYSER
// ═══════════════════════════════════════════════════════════════════════════════
bool runBreathalyserTest() {
  display.clearDisplay();
  display.setTextSize(1); display.setCursor(0, 0);
  display.println(F("BREATHALYSER"));
  display.println(F("------------"));
  display.println(F("Blow into sensor..."));
  display.display();

  delay(1000);

  // ── 30 s buffer — sensor stabilises after the breath sample ──────────────
  const unsigned long BUFFER_MS = 30000UL;
  unsigned long bufStart = millis();
  const char* dots[] = { "   ", ".  ", ".. ", "..." };
  int dotFrame = 0;

  while (millis() - bufStart < BUFFER_MS) {
    unsigned long elapsed = millis() - bufStart;
    int secsLeft = (BUFFER_MS - elapsed) / 1000;
    int barWidth  = map(elapsed, 0, BUFFER_MS, 0, 128);
    dotFrame = (elapsed / 500) % 4;  // cycle dot animation every 500 ms

    display.clearDisplay();
    display.setTextSize(1); display.setCursor(0, 0);
    display.println(F("BREATHALYSER"));
    display.println(F("------------"));
    display.println();
    display.println(F("Processing result"));
    display.setCursor(0, 32);
    display.print(dots[dotFrame]);
    display.setCursor(0, 46);
    display.print(F("Ready in: "));
    display.print(secsLeft);
    display.println(F("s"));
    display.fillRect(0, 56, barWidth, 7, SSD1306_WHITE);
    display.drawRect(0, 56, 128, 7, SSD1306_WHITE);
    display.display();

    delay(100);
  }

  // ── Take the actual readings now that the sample has settled ─────────────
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

  results.breathalyserValue = sum / numReadings;

  // Convert raw ADC reading to BAC % using calibration curve:
  // BAC = 4e-8 * x^3 - 8e-5 * x^2 + 0.0537 * x - 12.557
  float x = (float)results.breathalyserValue;
  float bac = 4e-8f * x*x*x - 8e-5f * x*x + 0.0537f * x - 12.557f;
  if (bac < 0.0f) bac = 0.0f;  // clamp negatives at low readings
  results.breathalyserValue = bac;  // store BAC % back into struct

  display.clearDisplay();
  display.setTextSize(1); display.setCursor(0, 0);
  display.println(F("BREATHALYSER"));
  display.println(F("------------"));
  display.println();
  display.print(F("BAC: "));
  display.print(bac, 3);
  display.println(F("%"));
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
  display.print(F("Time: "));
  display.print(results.reactionTime);
  display.println(F(" ms"));
  display.println();

  bool passed = results.reactionTime <= REACTION_TIME_LIMIT;
  display.setTextSize(2); display.println(passed ? F("PASS") : F("FAIL"));
  display.setTextSize(1); display.println(passed ? F("Quick!") : F("Too slow"));
  display.display();
  return passed;
}


// ═══════════════════════════════════════════════════════════════════════════════
// TEST: BALANCE
// ═══════════════════════════════════════════════════════════════════════════════
bool runBalanceTest() {
  display.clearDisplay();
  display.setTextSize(1); display.setCursor(0, 0);
  display.println(F("BALANCE TEST"));
  display.println(F("------------"));
  display.println();
  display.println(F("Hold Arduino flat"));
  display.println(F("for 5 seconds"));
  display.println();
  display.println(F("Get ready..."));
  display.display();

  delay(2000);

  unsigned long balanceStartTime = 0;
  bool balancing = false;
  unsigned long testStartTime = millis();

  while (millis() - testStartTime < BALANCE_TIMEOUT) {
    float x, y, z;
    if (IMU.accelerationAvailable()) {
      IMU.readAcceleration(x, y, z);
      float pitch = atan2(y, sqrt(x * x + z * z)) * 180.0 / PI;
      float roll  = atan2(x, sqrt(y * y + z * z)) * 180.0 / PI;
      bool isLevel = (abs(pitch) < BALANCE_THRESHOLD) && (abs(roll) < BALANCE_THRESHOLD);

      if (isLevel) {
        if (!balancing) { balanceStartTime = millis(); balancing = true; }
        unsigned long balanceTime = millis() - balanceStartTime;

        display.clearDisplay();
        display.setTextSize(1); display.setCursor(0, 0);
        display.println(F("BALANCE TEST"));
        display.println(F("------------"));
        display.println();
        display.setTextSize(2); display.setCursor(20, 20);
        display.println(F("LEVEL!"));
        display.setTextSize(1); display.setCursor(0, 45);
        display.print(F("Time: "));
        display.print(balanceTime / 1000.0, 1);
        display.println(F("s"));
        int barWidth = map(balanceTime, 0, BALANCE_DURATION, 0, 128);
        display.fillRect(0, 56, barWidth, 8, SSD1306_WHITE);
        display.drawRect(0, 56, 128, 8, SSD1306_WHITE);
        display.display();

        if (balanceTime >= BALANCE_DURATION) {
          delay(500); displayBalanceResult(true); return true;
        }
      } else {
        if (balancing) { displayBalanceResult(false); return false; }
        balancing = false;
        display.clearDisplay();
        display.setTextSize(1); display.setCursor(0, 0);
        display.println(F("BALANCE TEST"));
        display.println(F("------------"));
        display.println();
        display.println(F("NOT LEVEL!"));
        display.println();
        // Keep values short to avoid wrapping
        display.print(F("P: ")); display.println(pitch, 1);
        display.print(F("R: ")); display.println(roll, 1);
        display.display();
      }
    }
    delay(50);
  }
  displayBalanceResult(false);
  return false;
}

void displayBalanceResult(bool passed) {
  display.clearDisplay();
  display.setTextSize(1); display.setCursor(0, 0);
  display.println(F("BALANCE TEST"));
  display.println(F("------------"));
  display.println();
  display.setTextSize(2); display.println(passed ? F("PASS") : F("FAIL"));
  display.setTextSize(1); display.println();
  display.println(passed ? F("Steady!") : F("Too wobbly"));
  display.display();
}


// ═══════════════════════════════════════════════════════════════════════════════
// TEST: HEART RATE
// Samples the MAX30102 for up to HR_SAMPLE_DURATION ms.
// Computes the AVERAGE BPM across all valid readings.
// PASS if average <= HR_FAIL_THRESHOLD.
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

  delay(3000);  // give user time to place finger

  unsigned long testStart = millis();
  long bpmSum = 0;
  int validReadings = 0;

  while (millis() - testStart < HR_SAMPLE_DURATION) {
    // Trigger a reading — result stored in sensor struct
    hrSensor.getHeartbeatSPO2();
    int bpm = hrSensor._sHeartbeatSPO2.Heartbeat;

    // Filter out noise — typical resting HR is 40–200 bpm
    if (bpm > 30 && bpm < 250) {
      bpmSum += bpm;
      validReadings++;
    }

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
      display.setTextSize(2);
      display.println(bpm > 30 ? bpm : avgBPM);
      display.setTextSize(1);
      display.print(F("Avg: ")); display.print(avgBPM); display.println(F(" bpm"));
    }

    display.setCursor(0, 48);
    display.print(F("Left: "));
    display.print(secsLeft);
    display.println(F("s"));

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
    display.print(F("Avg: "));
    display.print(avgBPM);
    display.println(F(" bpm"));
    display.println();
    display.setTextSize(2);
    display.println(passed ? F("PASS") : F("FAIL"));
    display.setTextSize(1);
    display.println(passed ? F("Normal range") : F("HR elevated"));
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
  display.print(F("Balanc: "));
  display.println(results.balanceDone      ? (results.balancePass      ? F("PASS") : F("FAIL")) : F("--"));
  display.print(F("Heart:  "));
  display.println(results.heartrateDone    ? (results.heartratePass    ? F("PASS") : F("FAIL")) : F("--"));

  bool allDone = results.breathalyserDone && results.reactionDone
              && results.balanceDone      && results.heartrateDone;
  if (allDone) {
    int passed = (results.breathalyserPass ? 1 : 0)
               + (results.reactionPass     ? 1 : 0)
               + (results.balancePass      ? 1 : 0)
               + (results.heartratePass    ? 1 : 0);
    display.println();
    display.setTextSize(2);
    display.println(passed == 4 ? F("SOBER") : F("IMPAIRED"));
    playMelody(passed == 4);
  } else {
    display.println();
    display.println(F("Not all done yet"));
  }

  display.setTextSize(1);
  display.println(F("SELECT = restart"));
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

          // ── /data JSON endpoint ──
          if (request.indexOf("GET /data") >= 0) {
            client.println("HTTP/1.1 200 OK");
            client.println("Content-type:application/json");
            client.println("Access-Control-Allow-Origin: *");
            client.println("Connection: close");
            client.println();
            client.print("{");
            client.print("\"alcoholResult\":\""    ); client.print(alcoholResult    ); client.print("\",");
            client.print("\"alcoholBadge\":\""     ); client.print(alcoholBadge     ); client.print("\",");
            client.print("\"alcoholBadgeText\":\"" ); client.print(alcoholBadgeText ); client.print("\",");
            client.print("\"alcoholStatus\":\""    ); client.print(alcoholStatus    ); client.print("\",");
            client.print("\"reactionResult\":\""   ); client.print(reactionResult   ); client.print("\",");
            client.print("\"reactionBadge\":\""    ); client.print(reactionBadge    ); client.print("\",");
            client.print("\"reactionBadgeText\":\""); client.print(reactionBadgeText); client.print("\",");
            client.print("\"reactionStatus\":\""   ); client.print(reactionStatus   ); client.print("\",");
            client.print("\"balanceResult\":\""    ); client.print(balanceResult    ); client.print("\",");
            client.print("\"balanceBadge\":\""     ); client.print(balanceBadge     ); client.print("\",");
            client.print("\"balanceBadgeText\":\"" ); client.print(balanceBadgeText ); client.print("\",");
            client.print("\"balanceStatus\":\""    ); client.print(balanceStatus    ); client.print("\",");
            client.print("\"hrResult\":\""         ); client.print(hrResult         ); client.print("\",");
            client.print("\"hrBadge\":\""          ); client.print(hrBadge          ); client.print("\",");
            client.print("\"hrBadgeText\":\""      ); client.print(hrBadgeText      ); client.print("\",");
            client.print("\"hrStatus\":\""         ); client.print(hrStatus         ); client.print("\",");
            client.print("\"overallResult\":\""    ); client.print(overallResult    ); client.print("\",");
            client.print("\"overallColor\":\""     ); client.print(overallColor     ); client.print("\",");
            client.print("\"overallSub\":\""       ); client.print(overallSub       ); client.print("\"");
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

  // ── JavaScript ───────────────────────────────────────────────────────────
  client.println("<script>");
  client.println("function setB(id,cls,txt){var e=document.getElementById(id);e.className='badge '+cls;e.textContent=txt;}");
  client.println("function refresh(){");
  client.println(" fetch('/data').then(r=>r.json()).then(d=>{");
  client.println("  document.getElementById('st-alc').textContent=d.alcoholStatus;");
  client.println("  document.getElementById('st-rea').textContent=d.reactionStatus;");
  client.println("  document.getElementById('st-bal').textContent=d.balanceStatus;");
  client.println("  document.getElementById('st-hr').textContent=d.hrStatus;");
  client.println("  setB('bb-alc',d.alcoholBadge,d.alcoholBadge==='p'?'--':d.alcoholResult+' / '+d.alcoholBadgeText);");
  client.println("  setB('bb-rea',d.reactionBadge,d.reactionBadge==='p'?'--':d.reactionResult+' / '+d.reactionBadgeText);");
  client.println("  setB('bb-bal',d.balanceBadge,d.balanceBadge==='p'?'--':d.balanceResult+' / '+d.balanceBadgeText);");
  client.println("  setB('bb-hr',d.hrBadge,d.hrBadge==='p'?'--':d.hrResult+' / '+d.hrBadgeText);");
  client.println("  var vd=document.getElementById('verdict');");
  client.println("  var vv=document.getElementById('vv');");
  client.println("  var vs=document.getElementById('vs');");
  client.println("  var adv=document.getElementById('advice');");
  client.println("  var ai=document.getElementById('advice-items');");
  client.println("  var alcD=d.alcoholBadge!=='p';var reaD=d.reactionBadge!=='p';");
  client.println("  var balD=d.balanceBadge!=='p';var hrD=d.hrBadge!=='p';");
  client.println("  var done=alcD&&reaD&&balD&&hrD;");
  client.println("  var cnt=(alcD?1:0)+(reaD?1:0)+(balD?1:0)+(hrD?1:0);");
  client.println("  if(cnt===0){vv.textContent='Awaiting tests';vs.textContent='Run all four tests on the device.';vd.className='verdict';adv.style.display='none';return;}");
  client.println("  if(!done){vv.textContent='In progress';vs.textContent=cnt+' of 4 tests complete.';vd.className='verdict';adv.style.display='none';return;}");
  client.println("  var alcP=d.alcoholBadge==='ok';var reaP=d.reactionBadge==='ok';");
  client.println("  var balP=d.balanceBadge==='ok';var hrP=d.hrBadge==='ok';");
  client.println("  var failed=(alcP?0:1)+(reaP?0:1)+(balP?0:1)+(hrP?0:1);");
  client.println("  var cls,h,s;");
  client.println("  if(failed===0){cls='clear';h='All clear';s='No significant indicators of impairment. Always use your own judgement before driving.';}");
  client.println("  else if(failed===1){cls='caution';h='Caution';s='One indicator elevated. Wait and retest before driving.';}");
  client.println("  else if(failed<=3){cls='caution';h='Do not drive';s='Multiple indicators suggest impairment. Arrange alternative transport.';}");
  client.println("  else{cls='fail';h='Do not drive';s='All tests indicate significant impairment. Do not drive. Contact someone you trust for help.';}");
  client.println("  vd.className='verdict '+cls;vv.textContent=h;vs.textContent=s;");
  client.println("  var lines=[];");
  client.println("  if(alcP)lines.push({d:'ok',t:'Breath sample clear. No alcohol detected above threshold.'});");
  client.println("  else lines.push({d:'fl',t:'Alcohol detected. Effects reduce ~1 unit/hour. Avoid driving until retested clear.'});");
  client.println("  if(reaP)lines.push({d:'ok',t:'Reaction time within a normal range.'});");
  client.println("  else lines.push({d:'wn',t:'Delayed reaction detected. Slower reactions significantly increase stopping distance.'});");
  client.println("  if(balP)lines.push({d:'ok',t:'Balance and stability appear normal.'});");
  client.println("  else lines.push({d:'fl',t:'Balance impairment detected. Can affect vehicle handling and spatial awareness.'});");
  client.println("  if(hrP)lines.push({d:'ok',t:'Heart rate within a normal range. No elevated stress response detected.'});");
  client.println("  else lines.push({d:'fl',t:'Elevated heart rate detected (>130 bpm). High HR can indicate intoxication or stress affecting driving ability.'});");
  client.println("  ai.innerHTML=lines.map(function(a){return '<div class=\"aitem\"><div class=\"adot '+a.d+'\"></div><div class=\"atxt\">'+a.t+'</div></div>';}).join('');");
  client.println("  adv.style.display='block';");
  client.println(" }).catch(function(){});");
  client.println("}");
  client.println("setInterval(refresh,3000);window.onload=refresh;");
  client.println("</script>");

  // ── CSS ──────────────────────────────────────────────────────────────────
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
  client.println(".advice{background:#ffffff;border:1px solid #e7e5e4;border-radius:10px;padding:14px;display:none}");
  client.println(".alabel{font-size:10px;text-transform:uppercase;letter-spacing:.08em;color:#a8a29e;margin-bottom:10px}");
  client.println(".aitem{display:flex;gap:10px;margin-bottom:10px;align-items:flex-start}");
  client.println(".aitem:last-child{margin-bottom:0}");
  client.println(".adot{width:6px;height:6px;border-radius:50%;margin-top:4px;flex-shrink:0}");
  client.println(".adot.ok{background:#16a34a}.adot.wn{background:#ea580c}.adot.fl{background:#dc2626}");
  client.println(".atxt{font-size:12px;color:#57534e;line-height:1.5}");
  client.println(".note{font-size:10px;color:#a8a29e;text-align:center;margin-top:12px}");
  client.println("</style></head><body>");

  // ── HTML body ─────────────────────────────────────────────────────────────
  client.println("<div class='hdr'>");
  client.println("<div><div class='title'>Sobriety<br>Suite</div><div class='sub'>Assessment results</div></div>");
  client.println("<div class='tag'><div class='tagdot'></div>device online</div>");
  client.println("</div>");

  client.println("<div class='body'><div class='list'>");

  // Breathalyser row
  client.println("<div class='item'><div class='ileft'><div class='iicon'>BRE</div>");
  client.println("<div><div class='iname'>Breathalyser</div>");
  client.print("<div class='ist' id='st-alc'>"); client.print(alcoholStatus); client.println("</div></div></div>");
  client.print("<span class='badge "); client.print(alcoholBadge); client.print("' id='bb-alc'>");
  client.print(alcoholBadge == "p" ? "--" : alcoholResult + " / " + alcoholBadgeText);
  client.println("</span></div>");

  // Reaction row
  client.println("<div class='item'><div class='ileft'><div class='iicon'>REA</div>");
  client.println("<div><div class='iname'>Reaction time</div>");
  client.print("<div class='ist' id='st-rea'>"); client.print(reactionStatus); client.println("</div></div></div>");
  client.print("<span class='badge "); client.print(reactionBadge); client.print("' id='bb-rea'>");
  client.print(reactionBadge == "p" ? "--" : reactionResult + " / " + reactionBadgeText);
  client.println("</span></div>");

  // Balance row
  client.println("<div class='item'><div class='ileft'><div class='iicon'>BAL</div>");
  client.println("<div><div class='iname'>Balance test</div>");
  client.print("<div class='ist' id='st-bal'>"); client.print(balanceStatus); client.println("</div></div></div>");
  client.print("<span class='badge "); client.print(balanceBadge); client.print("' id='bb-bal'>");
  client.print(balanceBadge == "p" ? "--" : balanceResult + " / " + balanceBadgeText);
  client.println("</span></div>");

  // Heart rate row
  client.println("<div class='item'><div class='ileft'><div class='iicon'>HR</div>");
  client.println("<div><div class='iname'>Heart rate</div>");
  client.print("<div class='ist' id='st-hr'>"); client.print(hrStatus); client.println("</div></div></div>");
  client.print("<span class='badge "); client.print(hrBadge); client.print("' id='bb-hr'>");
  client.print(hrBadge == "p" ? "--" : hrResult + " / " + hrBadgeText);
  client.println("</span></div>");

  client.println("</div>"); // end list

  client.println("<div class='sep'></div>");
  client.println("<div class='vlabel'>Overall verdict</div>");

  // Server-side initial verdict (JS updates this live)
  bool allDone4 = (alcoholBadge != "p" && reactionBadge != "p" && balanceBadge != "p" && hrBadge != "p");
  int failed4 = 0;
  if (alcoholBadge  != "p" && alcoholBadge  != "ok") failed4++;
  if (reactionBadge != "p" && reactionBadge != "ok") failed4++;
  if (balanceBadge  != "p" && balanceBadge  != "ok") failed4++;
  if (hrBadge       != "p" && hrBadge       != "ok") failed4++;

  String vClass = "verdict", vHead = "Awaiting tests", vSub = "Run all four tests on the device.";
  if (allDone4) {
    if      (failed4 == 0) { vClass="verdict clear";   vHead="All clear";     vSub="No significant indicators of impairment detected."; }
    else if (failed4 == 1) { vClass="verdict caution"; vHead="Caution";       vSub="One indicator elevated. Retest before driving."; }
    else if (failed4 <= 3) { vClass="verdict caution"; vHead="Do not drive";  vSub="Multiple indicators of impairment. Arrange alternative transport."; }
    else                   { vClass="verdict fail";    vHead="Do not drive";  vSub="All tests failed. Do not drive."; }
  }

  client.print("<div class='"); client.print(vClass); client.println("' id='verdict'>");
  client.print("<div id='vv'>"); client.print(vHead); client.println("</div>");
  client.print("<div id='vs'>"); client.print(vSub);  client.println("</div>");
  client.println("</div>");

  client.println("<div class='advice' id='advice'><div class='alabel'>Advice</div><div id='advice-items'></div></div>");
  client.println("<p class='note'>Updates every 3s &bull; WiFi: SobrietySuite &bull; 192.168.4.1</p>");
  client.println("</div></body></html>");
  client.println();
}
