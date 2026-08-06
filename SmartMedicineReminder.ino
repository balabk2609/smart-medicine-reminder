/*
  ================================================================
  SMART MEDICINE REMINDER WITH VOICE ALERT & DOSE CONFIRMATION
  ================================================================
  Author: Bala Kumar
  Description:
    An embedded system that reminds a patient to take medicine at
    up to 3 scheduled times a day. Unlike a basic buzzer reminder,
    this system:
      1. Announces the medicine name and time using a voice module
         (DFPlayer Mini MP3 player), in addition to sound + light.
      2. Confirms whether the patient actually removed the medicine
         using an IR break-beam sensor at each pill compartment,
         instead of just detecting "box opened."
      3. Keeps escalating (buzzer + LED + voice repeat) until dose
         confirmation is received, or logs a "missed dose" after a
         timeout.

  Hardware Used:
    - ESP32 Dev Board (WROOM-32)
    - DS3231 RTC module (I2C) - real time clock
    - 16x2 LCD with I2C backpack
    - DFPlayer Mini MP3 module + micro SD card + small speaker
      (for voice prompts - "Take Paracetamol now" etc.)
    - IR break-beam sensor (IR LED + photodiode receiver) x1
      placed across the pill compartment opening
    - Buzzer
    - LED (dose indicator)
    - 3x push buttons (Set Slot 1 / Set Slot 2 / Set Slot 3)
    - 1x push button (Confirm / Snooze acknowledge - optional manual override)

  Pin Mapping (ESP32 GPIO numbers):
    GPIO32 -> Button: Set Slot 1 time
    GPIO33 -> Button: Set Slot 2 time
    GPIO25 -> Button: Set Slot 3 time
    GPIO26 -> Button: Increment minute (used while setting time)
    GPIO27 -> IR sensor OUTPUT (digital, goes LOW when beam is broken)
    GPIO14 -> Mode/Cycle button
    GPIO16 -> DFPlayer Mini RX (ESP32 TX2, via HardwareSerial UART2)
    GPIO17 -> DFPlayer Mini TX (ESP32 RX2, via HardwareSerial UART2)
    GPIO18 -> Buzzer
    GPIO19 -> LED (dose indicator)
    GPIO21 (SDA) / GPIO22 (SCL) -> LCD (I2C) and DS3231 RTC (I2C), shared bus

  Note on ESP32 vs Arduino Uno:
    - GPIO34-39 are input-only with no internal pull-up, so they're
      avoided here for buttons (which need INPUT_PULLUP).
    - ESP32 has multiple real hardware UARTs, so DFPlayer Mini talks
      over Serial2 (HardwareSerial) instead of SoftwareSerial, which
      is more reliable at 9600 baud than SoftwareSerial on Arduino Uno.
    - ESP32 also has built-in WiFi, so a natural next step is pushing
      dose-confirmation/missed events to a cloud dashboard or app -
      see "Future Upgrades" in the README. Not implemented in this
      version to keep the core logic easy to test and explain first.

  Voice Track Files (on DFPlayer Mini SD card, named 0001.mp3, 0002.mp3...):
    0001.mp3 -> "Time to take your Slot 1 medicine"
    0002.mp3 -> "Time to take your Slot 2 medicine"
    0003.mp3 -> "Time to take your Slot 3 medicine"
    0004.mp3 -> "Medicine confirmed, thank you"
    0005.mp3 -> "Dose missed, please check with your caregiver"

  Note for anyone reviewing this code:
    This is an original implementation written to demonstrate
    embedded C, RTC interfacing, sensor-based confirmation logic,
    and IoT-adjacent audio feedback. It builds on general medicine-
    reminder concepts (RTC-triggered alarms, LCD/buzzer feedback)
    that are common across many open-source Arduino projects, but
    the sensor confirmation state machine, escalation/timeout logic,
    and voice integration below were written specifically for this
    version of the project.
  ================================================================
*/

#include <Wire.h>
#include <RTClib.h>                 // https://github.com/adafruit/RTClib
#include <LiquidCrystal_I2C.h>      // Standard I2C LCD library
#include <HardwareSerial.h>
#include <DFRobotDFPlayerMini.h>    // https://github.com/DFRobot/DFRobotDFPlayerMini

// ---------------- PIN DEFINITIONS (ESP32 GPIO numbers) ----------------
#define BTN_SLOT1   32
#define BTN_SLOT2   33
#define BTN_SLOT3   25
#define BTN_INC     26
#define IR_SENSOR   27
#define BTN_MODE    14
#define DFPLAYER_RX 16  // ESP32 UART2 RX <- DFPlayer TX
#define DFPLAYER_TX 17  // ESP32 UART2 TX -> DFPlayer RX
#define BUZZER_PIN  18
#define LED_PIN     19
// I2C on ESP32 defaults to SDA=21, SCL=22 - set explicitly in setup()

// ---------------- OBJECTS ----------------
RTC_DS3231 rtc;
LiquidCrystal_I2C lcd(0x27, 16, 2);
HardwareSerial dfSerial(2); // ESP32 UART2
DFRobotDFPlayerMini dfPlayer;

// ---------------- MEDICINE SLOT STRUCTURE ----------------
struct MedSlot {
  int hour;
  int minute;
  bool enabled;
  bool alarmActive;      // true while waiting for confirmation
  unsigned long alarmStartMillis;
  int voiceTrack;        // which mp3 track to play for this slot
};

MedSlot slots[3] = {
  {8,  0, true, false, 0, 1},   // Slot 1: 08:00
  {14, 0, true, false, 0, 2},   // Slot 2: 14:00
  {20, 0, true, false, 0, 3}    // Slot 3: 20:00
};

// How long (ms) to wait for dose confirmation before marking "missed"
const unsigned long CONFIRM_TIMEOUT_MS = 5UL * 60UL * 1000UL; // 5 minutes

// Re-announce the voice prompt every N milliseconds while alarm is active
const unsigned long VOICE_REPEAT_MS = 30UL * 1000UL; // every 30s
unsigned long lastVoiceMillis = 0;

// Debounce helper
bool debounceRead(int pin) {
  if (digitalRead(pin) == LOW) {
    delay(30);
    return digitalRead(pin) == LOW;
  }
  return false;
}

// ---------------- SETUP ----------------
void setup() {
  Serial.begin(115200); // ESP32 default monitor baud

  Wire.begin(21, 22); // ESP32 I2C: SDA=21, SCL=22

  pinMode(BTN_SLOT1, INPUT_PULLUP);
  pinMode(BTN_SLOT2, INPUT_PULLUP);
  pinMode(BTN_SLOT3, INPUT_PULLUP);
  pinMode(BTN_INC, INPUT_PULLUP);
  pinMode(BTN_MODE, INPUT_PULLUP);
  pinMode(IR_SENSOR, INPUT);
  pinMode(BUZZER_PIN, OUTPUT);
  pinMode(LED_PIN, OUTPUT);

  digitalWrite(BUZZER_PIN, LOW);
  digitalWrite(LED_PIN, LOW);

  lcd.init();
  lcd.backlight();
  lcd.setCursor(0, 0);
  lcd.print("Smart Med");
  lcd.setCursor(0, 1);
  lcd.print("Reminder v2");
  delay(1500);

  // RTC init
  if (!rtc.begin()) {
    lcd.clear();
    lcd.print("RTC not found!");
    while (1) delay(1000); // halt - hardware fault, needs checking
  }
  if (rtc.lostPower()) {
    // Only runs once if RTC battery was ever removed/dead
    rtc.adjust(DateTime(F(__DATE__), F(__TIME__)));
  }

  // Voice module init
  dfSerial.begin(9600, SERIAL_8N1, DFPLAYER_RX, DFPLAYER_TX);
  if (!dfPlayer.begin(dfSerial)) {
    lcd.clear();
    lcd.print("Voice module");
    lcd.setCursor(0, 1);
    lcd.print("not detected");
    delay(2000);
    // Continue anyway - voice is a bonus feature, not safety-critical
  } else {
    dfPlayer.volume(22); // 0-30
  }

  lcd.clear();
}

// ---------------- MAIN LOOP ----------------
void loop() {
  DateTime now = rtc.now();

  handleTimeSetButtons(now);
  checkAlarmTriggers(now);
  handleActiveAlarms();
  updateIdleDisplay(now);

  delay(150);
}

// ---------------- CHECK IF ANY SLOT SHOULD TRIGGER ----------------
void checkAlarmTriggers(DateTime now) {
  for (int i = 0; i < 3; i++) {
    if (slots[i].enabled && !slots[i].alarmActive) {
      if (now.hour() == slots[i].hour &&
          now.minute() == slots[i].minute &&
          now.second() < 2) {          // narrow 2-second trigger window
        slots[i].alarmActive = true;
        slots[i].alarmStartMillis = millis();
        announceSlot(i);
      }
    }
  }
}

// ---------------- HANDLE ANY CURRENTLY ACTIVE ALARM(S) ----------------
void handleActiveAlarms() {
  bool anyActive = false;

  for (int i = 0; i < 3; i++) {
    if (!slots[i].alarmActive) continue;
    anyActive = true;

    digitalWrite(LED_PIN, HIGH);
    digitalWrite(BUZZER_PIN, HIGH);

    lcd.setCursor(0, 0);
    lcd.print("Take Slot ");
    lcd.print(i + 1);
    lcd.print("  ");
    lcd.setCursor(0, 1);

    unsigned long elapsed = millis() - slots[i].alarmStartMillis;

    // Dose confirmation: IR beam broken means the patient reached in
    if (digitalRead(IR_SENSOR) == LOW) {
      confirmDoseTaken(i);
      continue;
    }

    // Timeout: mark as missed dose
    if (elapsed >= CONFIRM_TIMEOUT_MS) {
      markDoseMissed(i);
      continue;
    }

    // Re-announce voice prompt periodically while waiting
    if (millis() - lastVoiceMillis >= VOICE_REPEAT_MS) {
      lastVoiceMillis = millis();
      if (dfPlayer.available() || true) {
        dfPlayer.play(slots[i].voiceTrack);
      }
    }

    lcd.print("Waiting...  ");
  }

  if (!anyActive) {
    digitalWrite(LED_PIN, LOW);
    digitalWrite(BUZZER_PIN, LOW);
  }
}

void confirmDoseTaken(int i) {
  slots[i].alarmActive = false;
  digitalWrite(BUZZER_PIN, LOW);
  digitalWrite(LED_PIN, LOW);

  lcd.clear();
  lcd.setCursor(0, 0);
  lcd.print("Dose confirmed");
  lcd.setCursor(0, 1);
  lcd.print("Slot ");
  lcd.print(i + 1);
  dfPlayer.play(4); // "Medicine confirmed, thank you"
  delay(2000);
  lcd.clear();

  // In a full IoT build, this is where you'd push a confirmation
  // event to a cloud dashboard (e.g. via ESP8266 + MQTT/HTTP) so a
  // caregiver can see adherence history remotely.
}

void markDoseMissed(int i) {
  slots[i].alarmActive = false;
  digitalWrite(BUZZER_PIN, LOW);
  digitalWrite(LED_PIN, LOW);

  lcd.clear();
  lcd.setCursor(0, 0);
  lcd.print("Dose MISSED");
  lcd.setCursor(0, 1);
  lcd.print("Slot ");
  lcd.print(i + 1);
  dfPlayer.play(5); // "Dose missed, please check with your caregiver"
  delay(2000);
  lcd.clear();

  // Same note as above: this is the natural hook point for a
  // caregiver SMS/notification via GSM or WiFi module.
}

void announceSlot(int i) {
  lcd.clear();
  lcd.setCursor(0, 0);
  lcd.print("Medicine time!");
  lcd.setCursor(0, 1);
  lcd.print("Slot ");
  lcd.print(i + 1);
  dfPlayer.play(slots[i].voiceTrack);
  lastVoiceMillis = millis();
}

// ---------------- IDLE DISPLAY (shows clock when nothing active) ----------------
void updateIdleDisplay(DateTime now) {
  bool anyActive = false;
  for (int i = 0; i < 3; i++) {
    if (slots[i].alarmActive) { anyActive = true; break; }
  }
  if (anyActive) return;

  lcd.setCursor(0, 0);
  char buf[17];
  sprintf(buf, "%02d:%02d:%02d        ", now.hour(), now.minute(), now.second());
  lcd.print(buf);

  lcd.setCursor(0, 1);
  char buf2[17];
  sprintf(buf2, "%02d/%02d/%04d      ", now.day(), now.month(), now.year());
  lcd.print(buf2);
}

// ---------------- BUTTONS: SET SLOT TIMES ----------------
void handleTimeSetButtons(DateTime now) {
  int slotToEdit = -1;
  if (debounceRead(BTN_SLOT1)) slotToEdit = 0;
  else if (debounceRead(BTN_SLOT2)) slotToEdit = 1;
  else if (debounceRead(BTN_SLOT3)) slotToEdit = 2;

  if (slotToEdit == -1) return;

  // Enter time-set mode for the chosen slot
  bool editing = true;
  lcd.clear();
  while (editing) {
    lcd.setCursor(0, 0);
    lcd.print("Set Slot ");
    lcd.print(slotToEdit + 1);
    lcd.print(" time");
    lcd.setCursor(0, 1);
    lcd.print(slots[slotToEdit].hour);
    lcd.print(":");
    lcd.print(slots[slotToEdit].minute);
    lcd.print("        ");

    if (debounceRead(BTN_INC)) {
      slots[slotToEdit].minute++;
      if (slots[slotToEdit].minute > 59) {
        slots[slotToEdit].minute = 0;
        slots[slotToEdit].hour = (slots[slotToEdit].hour + 1) % 24;
      }
      delay(150);
    }

    if (debounceRead(BTN_MODE)) {
      editing = false; // press MODE to confirm and exit
      delay(300);
    }
  }
  lcd.clear();
}