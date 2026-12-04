/*
 * Project: Whizzly
 * Author: Luke Reilly
 * Date: 12/03/2026
 * Description: Pocketable reminder device for a student with ADHD.
 *              Reminders are made on a Google Apps Script dashboard that reads
 *              the ChargerHub class calendar. Each reminder is tied to a class
 *              and fires in the first or last minute of that class.
 *              When a reminder fires: vibration motor + piezo tone + the class
 *              and reminder text on the 1.8" TFT. A / joystick press = Done,
 *              B or C = Snooze. Reminders are saved in EEPROM so they still
 *              fire with no cell signal (after the clock has synced once).
 *
 * Hardware:    Particle Boron LTE
 *              Adafruit 1.8" Color TFT Shield v2 (ST7735R + seesaw @ 0x2E),
 *                wired with jumpers through a perfboard (see WIRING.md)
 *              Coin vibration motor driven by an NPN transistor (with flyback diode)
 *              Passive piezo buzzer
 *
 * Libraries:   Adafruit_ST7735_RK (pulls in Adafruit_GFX_RK + Adafruit_BusIO_RK)
 *              Adafruit_Seesaw (Particle port, includes Adafruit_TFTShield18)
 */

#include "Particle.h"
#include "Adafruit_ST7735.h"
#include "Adafruit_TFTShield18.h"
#include <time.h>

SYSTEM_MODE(AUTOMATIC);
SYSTEM_THREAD(ENABLED);

SerialLogHandler logHandler(LOG_LEVEL_INFO);

// ---------------- Pins (Boron side, see WIRING.md) ----------------
const int TFT_CS    = D5;   // shield D10 (TFT chip select)
const int TFT_DC    = D6;   // shield D8  (TFT data/command)
const int TFT_RST   = -1;   // TFT reset is done by the seesaw chip
const int SD_CS     = D4;   // shield D4  (microSD chip select) - held HIGH, SD not used yet
const int MOTORPIN  = D8;   // NPN base (through 1k) -> vibration motor
const int BUZZPIN   = A2;   // passive piezo (through 100 ohm)
// SPI: SCK=D13, MOSI=D12, MISO=D11   I2C (seesaw): SDA=D0, SCL=D1

// ---------------- Tunables ----------------
const int TZ_STANDARD        = -7;      // Mountain Standard Time (UTC-7)
const int TONE_HZ            = 2700;    // most piezos are loudest around 2-4 kHz
const unsigned int PULSE_ON  = 350;     // ms motor/tone on per pulse
const unsigned int PULSE_OFF = 200;     // ms off between pulses
const int PULSES             = 3;       // pulses per burst
const unsigned int REBUZZ_MS = 30000;   // repeat the burst every 30 s until handled
const int MAX_BURSTS         = 4;       // then go quiet (screen stays up)
const uint32_t SNOOZE_SEC    = 180;     // B/C = snooze 3 minutes
const uint32_t GRACE_SEC     = 600;     // still fire up to 10 min after class ends
const uint32_t KEEP_SEC      = 86400;   // forget done/missed reminders after 1 day
const unsigned int SCREEN_ON_MS = 20000;// backlight off after 20 s idle (battery!)
const uint16_t BACKLIGHT_ON  = 0xFFFF;
const uint16_t BACKLIGHT_OFF = 0x0000;

// ---------------- Reminder storage (EEPROM) ----------------
const int MAXREM   = 16;
const int CLASSLEN = 24;
const int TEXTLEN  = 64;
const uint32_t STORE_MAGIC = 0x57485A31;   // "WHZ1"

enum RemState : uint8_t { REM_EMPTY = 0, REM_PENDING = 1, REM_ACTIVE = 2, REM_DONE = 3, REM_MISSED = 4 };

struct Reminder {
  uint32_t id;        // id from the dashboard (same id = update, so resends are safe)
  uint32_t fireAt;    // when to fire, UTC epoch seconds
  uint32_t endAt;     // class end, UTC epoch seconds (0 = unknown)
  uint8_t  state;     // RemState
  uint8_t  snoozes;
  uint8_t  pad[2];
  char cls[CLASSLEN]; // class name, e.g. "Biology"
  char text[TEXTLEN]; // e.g. "Turn in lab report"
};

struct Store {
  uint32_t magic;
  uint32_t count;     // not used for logic, handy when debugging
  Reminder rem[MAXREM];
};

static_assert(sizeof(Store) < 4000, "Store must fit in the Boron's 4 KB EEPROM");

Store store;

// ---------------- Objects / globals ----------------
Adafruit_ST7735 tft(TFT_CS, TFT_DC, TFT_RST);
Adafruit_TFTShield18 ss;
bool shieldOK = false;

int activeIdx = -1;               // reminder currently alerting, -1 = none
unsigned int burstStart = 0;      // millis() of the current burst
int burstCount = 0;
int pulseStep = -1;               // -1 = not pulsing; even = on, odd = off
int appliedStep = -1;             // last step written to the motor/buzzer pins
unsigned int pulseTimer = 0;

enum Screen { SCREEN_HOME, SCREEN_LIST, SCREEN_ALERT };
Screen screen = SCREEN_HOME;
bool needRedraw = true;
int lastMinuteDrawn = -1;
unsigned int lastActivity = 0;
bool backlightOn = false;

uint32_t lastButtons = 0;
unsigned int lastButtonRead = 0;
unsigned int lastTick = 0;
unsigned int lastSync = 0;

String upcoming = "[]";           // Particle.variable: [[id,fireAt,state],...]

// ---------------- Function prototypes ----------------
int addReminder(String cmd);
int deleteReminder(String cmd);
int testReminder(String cmd);
void loadStore();
void saveStore();
void updateUpcoming();
void applyTimeZone();
bool isMountainDST(time_t utc);
void checkReminders();
void startAlert(int idx);
void finishAlert(uint8_t newState);
void runPulses();
void stopPulses();
void readButtons();
void wake();
void drawScreen();
void drawHome();
void drawList();
void drawAlert();
void printWrapped(const char *text, int x, int y, int size, int maxChars, int maxLines);
void notify(const char *kind, const Reminder &r);
int nextPendingIdx();

void setup() {
  pinMode(MOTORPIN, OUTPUT);
  digitalWrite(MOTORPIN, LOW);
  pinMode(BUZZPIN, OUTPUT);

  // Keep both SPI devices deselected before anything talks on the bus
  pinMode(TFT_CS, OUTPUT);
  digitalWrite(TFT_CS, HIGH);
  pinMode(SD_CS, OUTPUT);
  digitalWrite(SD_CS, HIGH);

  // Cloud hooks first so the dashboard can reach us as soon as we connect
  Particle.function("addRem", addReminder);
  Particle.function("delRem", deleteReminder);
  Particle.function("testRem", testReminder);
  Particle.variable("upcoming", upcoming);

  loadStore();
  updateUpcoming();
  applyTimeZone();

  // seesaw (buttons, joystick, backlight, TFT reset)
  shieldOK = ss.begin();
  if (!shieldOK) {
    Log.error("seesaw not found at 0x2E - check SDA/SCL wiring and power");
  } else {
    Log.info("seesaw OK, version %08lx", (unsigned long)ss.getVersion());
    ss.setBacklight(BACKLIGHT_OFF);
    ss.tftReset(false);     // hold TFT in reset
    delay(10);
    ss.tftReset(true);      // release reset
    delay(120);
  }

  tft.initR(INITR_BLACKTAB);   // 1.8" shield uses the black-tab ST7735R
  tft.setRotation(1);          // landscape, 160 x 128
  tft.fillScreen(ST77XX_BLACK);
  tft.setTextWrap(false);

  wake();
  needRedraw = true;
}

void loop() {
  // Re-check DST once a minute, and resync the clock with the cloud once a day
  if (millis() - lastTick >= 1000) {
    lastTick = millis();
    static int tickCount = 0;
    if (++tickCount >= 60) {
      tickCount = 0;
      applyTimeZone();
    }
    checkReminders();
  }

  if (Particle.connected() && (lastSync == 0 || millis() - lastSync > 24UL * 3600UL * 1000UL)) {
    Particle.syncTime();
    lastSync = millis();
  }

  if (millis() - lastButtonRead >= 30) {
    lastButtonRead = millis();
    readButtons();
  }

  runPulses();

  // Alert re-buzz: repeat the burst every REBUZZ_MS until handled
  if (activeIdx >= 0 && pulseStep < 0 && burstCount < MAX_BURSTS && millis() - burstStart >= REBUZZ_MS) {
    burstStart = millis();
    burstCount++;
    appliedStep = -1;
    pulseStep = 0;
    pulseTimer = millis();
  }

  // Backlight timeout (stays on during an alert)
  if (shieldOK) {
    bool wantOn = (activeIdx >= 0) || (millis() - lastActivity < SCREEN_ON_MS);
    if (wantOn != backlightOn) {
      backlightOn = wantOn;
      ss.setBacklight(wantOn ? BACKLIGHT_ON : BACKLIGHT_OFF);
    }
  }

  // Redraw the clock once a minute, or right away when something changed
  if (Time.isValid() && Time.minute() != lastMinuteDrawn && screen != SCREEN_ALERT) {
    needRedraw = true;
  }
  if (needRedraw) {
    needRedraw = false;
    drawScreen();
  }
}

// =====================================================================
//  Cloud functions
// =====================================================================

// addRem: {"id":17,"at":1764886500,"end":1764891000,"cls":"Biology","txt":"Turn in lab report"}
// Returns the slot used (0-15), or a negative error code.
int addReminder(String cmd) {
  JSONValue obj = JSONValue::parseCopy(cmd.c_str());
  if (!obj.isObject()) {
    return -1;    // not JSON
  }

  Reminder r;
  memset(&r, 0, sizeof(r));
  JSONObjectIterator iter(obj);
  while (iter.next()) {
    if (iter.name() == "id") {
      r.id = (uint32_t)iter.value().toDouble();
    } else if (iter.name() == "at") {
      r.fireAt = (uint32_t)iter.value().toDouble();
    } else if (iter.name() == "end") {
      r.endAt = (uint32_t)iter.value().toDouble();
    } else if (iter.name() == "cls") {
      strlcpy(r.cls, (const char *)iter.value().toString(), CLASSLEN);
    } else if (iter.name() == "txt") {
      strlcpy(r.text, (const char *)iter.value().toString(), TEXTLEN);
    }
  }
  if (r.id == 0 || r.fireAt == 0) {
    return -2;    // missing id or time
  }
  if (Time.isValid() && r.endAt != 0 && Time.now() > (time_t)(r.endAt + GRACE_SEC)) {
    return -3;    // already over
  }
  r.state = REM_PENDING;

  // Same id already stored? Update it (unless it is alerting right now)
  int slot = -1;
  for (int i = 0; i < MAXREM; i++) {
    if (store.rem[i].state != REM_EMPTY && store.rem[i].id == r.id) {
      if (i == activeIdx) {
        return i;   // already ringing, leave it alone
      }
      slot = i;
      break;
    }
  }
  // Otherwise use an empty slot, or recycle the oldest done/missed one
  if (slot < 0) {
    uint32_t oldest = 0xFFFFFFFF;
    for (int i = 0; i < MAXREM; i++) {
      if (store.rem[i].state == REM_EMPTY) {
        slot = i;
        break;
      }
      if ((store.rem[i].state == REM_DONE || store.rem[i].state == REM_MISSED) && store.rem[i].fireAt < oldest) {
        oldest = store.rem[i].fireAt;
        slot = i;
      }
    }
  }
  if (slot < 0) {
    return -4;    // full of pending reminders
  }

  store.rem[slot] = r;
  saveStore();
  updateUpcoming();
  needRedraw = true;
  Log.info("added reminder %lu in slot %d: %s / %s", (unsigned long)r.id, slot, r.cls, r.text);
  return slot;
}

// delRem: "17" deletes id 17, "all" clears everything. Returns how many were removed.
int deleteReminder(String cmd) {
  int removed = 0;
  bool all = cmd.equalsIgnoreCase("all");
  uint32_t id = (uint32_t)cmd.toInt();
  for (int i = 0; i < MAXREM; i++) {
    if (store.rem[i].state == REM_EMPTY) {
      continue;
    }
    if (all || store.rem[i].id == id) {
      if (i == activeIdx) {
        finishAlert(REM_EMPTY);
      }
      memset(&store.rem[i], 0, sizeof(Reminder));
      removed++;
    }
  }
  if (removed > 0) {
    saveStore();
    updateUpcoming();
    needRedraw = true;
  }
  return removed;
}

// testRem: fires a test alert right now. Optional argument = text to show.
int testReminder(String cmd) {
  if (!Time.isValid()) {
    return -1;    // clock not synced yet
  }
  String text = cmd.length() > 0 ? cmd : String("Test reminder - press A");
  char buf[256];
  JSONBufferWriter w(buf, sizeof(buf) - 1);
  w.beginObject();
  w.name("id").value(1);                        // id 1 is reserved for tests
  w.name("at").value((unsigned int)Time.now());
  w.name("end").value((unsigned int)(Time.now() + 300));
  w.name("cls").value("Test");
  w.name("txt").value(text.c_str());
  w.endObject();
  w.buffer()[std::min(w.bufferSize(), w.dataSize())] = 0;
  return addReminder(String(buf));
}

// =====================================================================
//  Storage
// =====================================================================

void loadStore() {
  EEPROM.get(0, store);
  if (store.magic != STORE_MAGIC) {
    Log.info("EEPROM empty or old format, starting fresh");
    memset(&store, 0, sizeof(store));
    store.magic = STORE_MAGIC;
    saveStore();
  }
  // A reminder that was ringing when we lost power goes back to pending
  for (int i = 0; i < MAXREM; i++) {
    if (store.rem[i].state == REM_ACTIVE) {
      store.rem[i].state = REM_PENDING;
    }
  }
}

void saveStore() {
  uint32_t n = 0;
  for (int i = 0; i < MAXREM; i++) {
    if (store.rem[i].state == REM_PENDING || store.rem[i].state == REM_ACTIVE) {
      n++;
    }
  }
  store.count = n;
  EEPROM.put(0, store);
}

// Builds the "upcoming" cloud variable: [[id,fireAt,state],...]
void updateUpcoming() {
  String s = "[";
  bool first = true;
  for (int i = 0; i < MAXREM; i++) {
    const Reminder &r = store.rem[i];
    if (r.state == REM_EMPTY) {
      continue;
    }
    if (!first) {
      s += ",";
    }
    first = false;
    s += String::format("[%lu,%lu,%d]", (unsigned long)r.id, (unsigned long)r.fireAt, r.state);
  }
  s += "]";
  upcoming = s;
}

// =====================================================================
//  Time zone: America/Denver with US daylight saving rules
// =====================================================================

// Days since 1970-01-01 for a civil date (Howard Hinnant's algorithm)
static long daysFromCivil(int y, int m, int d) {
  y -= (m <= 2) ? 1 : 0;
  const int era = (y >= 0 ? y : y - 399) / 400;
  const int yoe = y - era * 400;
  const int doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
  const int doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  return (long)era * 146097L + (long)doe - 719468L;
}

// Day of month of the nth Sunday (n = 1, 2, ...) of a month
static int nthSunday(int year, int month, int n) {
  long days = daysFromCivil(year, month, 1);
  int weekday = (int)((days + 4) % 7);        // 1970-01-01 was a Thursday; 0 = Sunday
  int firstSunday = 1 + (7 - weekday) % 7;
  return firstSunday + 7 * (n - 1);
}

// US DST: 2nd Sunday in March 2:00 AM MST (09:00 UTC) to 1st Sunday in November 2:00 AM MDT (08:00 UTC)
bool isMountainDST(time_t utc) {
  struct tm t;
  gmtime_r(&utc, &t);
  int year = t.tm_year + 1900;
  time_t start = (time_t)daysFromCivil(year, 3, nthSunday(year, 3, 2)) * 86400 + 9 * 3600;
  time_t end   = (time_t)daysFromCivil(year, 11, nthSunday(year, 11, 1)) * 86400 + 8 * 3600;
  return utc >= start && utc < end;
}

void applyTimeZone() {
  Time.zone(TZ_STANDARD);
  Time.setDSTOffset(1.0);
  if (Time.isValid() && isMountainDST(Time.now())) {
    Time.beginDST();
  } else {
    Time.endDST();
  }
}

// =====================================================================
//  Reminder engine
// =====================================================================

void checkReminders() {
  if (!Time.isValid()) {
    return;   // no clock yet (cold boot with no signal) - can't know when to fire
  }
  uint32_t now = (uint32_t)Time.now();
  bool changed = false;

  for (int i = 0; i < MAXREM; i++) {
    Reminder &r = store.rem[i];
    uint32_t deadline = ((r.endAt > r.fireAt) ? r.endAt : r.fireAt) + GRACE_SEC;

    if (r.state == REM_PENDING && now >= r.fireAt) {
      if (now > deadline) {
        r.state = REM_MISSED;           // device was off/asleep through the whole window
        notify("missed", r);
        changed = true;
      } else if (activeIdx < 0) {
        startAlert(i);
        changed = true;
      }
    } else if (r.state == REM_ACTIVE && i == activeIdx && now > deadline) {
      finishAlert(REM_MISSED);          // nobody pressed anything
      changed = true;
    } else if ((r.state == REM_DONE || r.state == REM_MISSED) && now > r.fireAt + KEEP_SEC) {
      memset(&r, 0, sizeof(Reminder));  // tidy up old ones
      changed = true;
    }
  }

  if (changed) {
    saveStore();
    updateUpcoming();
    needRedraw = true;
  }
}

void startAlert(int idx) {
  activeIdx = idx;
  store.rem[idx].state = REM_ACTIVE;
  screen = SCREEN_ALERT;
  burstStart = millis();
  burstCount = 1;
  appliedStep = -1;
  pulseStep = 0;
  pulseTimer = millis();
  wake();
  needRedraw = true;
  notify("fired", store.rem[idx]);
  Log.info("ALERT: %s / %s", store.rem[idx].cls, store.rem[idx].text);
}

// newState: REM_DONE, REM_MISSED, REM_PENDING (snoozed) or REM_EMPTY (deleted)
void finishAlert(uint8_t newState) {
  if (activeIdx < 0) {
    return;
  }
  Reminder &r = store.rem[activeIdx];
  r.state = newState;
  if (newState == REM_PENDING) {
    r.fireAt = (uint32_t)Time.now() + SNOOZE_SEC;
    r.snoozes++;
    notify("snoozed", r);
  } else if (newState == REM_DONE) {
    notify("done", r);
  } else if (newState == REM_MISSED) {
    notify("missed", r);
  }
  activeIdx = -1;
  stopPulses();
  screen = SCREEN_HOME;
  saveStore();
  updateUpcoming();
  wake();
  needRedraw = true;
}

// Turns the motor and buzzer off and ends the current burst
void stopPulses() {
  pulseStep = -1;
  appliedStep = -1;
  digitalWrite(MOTORPIN, LOW);
  noTone(BUZZPIN);
}

// Non-blocking vibrate + beep pattern: PULSES x (on PULSE_ON, off PULSE_OFF)
void runPulses() {
  if (pulseStep < 0) {
    return;
  }
  bool on = (pulseStep % 2) == 0;
  if (pulseStep != appliedStep) {     // only touch the outputs when the step changes
    appliedStep = pulseStep;
    digitalWrite(MOTORPIN, on ? HIGH : LOW);
    if (on) {
      tone(BUZZPIN, TONE_HZ, 0);      // 0 = keep going until noTone()
    } else {
      noTone(BUZZPIN);
    }
  }
  unsigned int stepLen = on ? PULSE_ON : PULSE_OFF;
  if (millis() - pulseTimer >= stepLen) {
    pulseTimer = millis();
    pulseStep++;
    if (pulseStep >= PULSES * 2) {
      stopPulses();
    }
  }
}

// =====================================================================
//  Buttons & joystick (through the seesaw)
// =====================================================================

void readButtons() {
  if (!shieldOK) {
    return;
  }
  // seesaw inputs are pulled up: a pressed button reads 0, so invert
  uint32_t pressed = ~ss.readButtons() & TFTSHIELD_BUTTON_ALL;
  uint32_t edges = pressed & ~lastButtons;   // just pressed this read
  lastButtons = pressed;
  if (edges == 0) {
    return;
  }

  bool wasDark = !backlightOn;
  wake();

  if (screen == SCREEN_ALERT && activeIdx >= 0) {
    if (edges & (TFTSHIELD_BUTTON_1 | TFTSHIELD_BUTTON_IN)) {
      finishAlert(REM_DONE);                 // A or joystick press = done
    } else if (edges & (TFTSHIELD_BUTTON_2 | TFTSHIELD_BUTTON_3)) {
      finishAlert(REM_PENDING);              // B or C = snooze
    } else {
      stopPulses();                          // any other direction = just silence this burst
    }
    return;
  }

  if (wasDark) {
    needRedraw = true;                       // first press only wakes the screen
    return;
  }
  if (edges & (TFTSHIELD_BUTTON_DOWN | TFTSHIELD_BUTTON_RIGHT | TFTSHIELD_BUTTON_2)) {
    screen = SCREEN_LIST;
  } else if (edges & (TFTSHIELD_BUTTON_UP | TFTSHIELD_BUTTON_LEFT | TFTSHIELD_BUTTON_1)) {
    screen = SCREEN_HOME;
  }
  needRedraw = true;
}

void wake() {
  lastActivity = millis();
}

// =====================================================================
//  Display (160 x 128 landscape, default 6x8 font)
// =====================================================================

void drawScreen() {
  if (Time.isValid()) {
    lastMinuteDrawn = Time.minute();
  }
  switch (screen) {
    case SCREEN_ALERT: drawAlert(); break;
    case SCREEN_LIST:  drawList();  break;
    default:           drawHome();  break;
  }
}

// Top bar: cloud status + battery
static void drawStatusBar(uint16_t bg) {
  tft.fillRect(0, 0, 160, 12, bg);
  tft.setTextSize(1);
  tft.setTextColor(ST77XX_WHITE, bg);
  tft.setCursor(2, 2);
  tft.print(Particle.connected() ? "LTE" : "offline");
  float batt = System.batteryCharge();
  if (batt >= 0) {
    tft.setCursor(118, 2);
    tft.printf("%3d%%", (int)batt);
  }
}

int nextPendingIdx() {
  int best = -1;
  for (int i = 0; i < MAXREM; i++) {
    if (store.rem[i].state == REM_PENDING && (best < 0 || store.rem[i].fireAt < store.rem[best].fireAt)) {
      best = i;
    }
  }
  return best;
}

void drawHome() {
  tft.fillScreen(ST77XX_BLACK);
  drawStatusBar(ST77XX_BLUE);

  if (!Time.isValid()) {
    tft.setTextSize(1);
    tft.setTextColor(ST77XX_YELLOW, ST77XX_BLACK);
    tft.setCursor(4, 50);
    tft.print("Waiting for the clock");
    tft.setCursor(4, 62);
    tft.print("(needs signal once)");
    return;
  }

  // Big clock
  String hhmm = Time.format(Time.now(), "%l:%M");
  hhmm.trim();
  tft.setTextSize(4);
  tft.setTextColor(ST77XX_WHITE, ST77XX_BLACK);
  int w = hhmm.length() * 24;
  tft.setCursor((160 - w) / 2, 22);
  tft.print(hhmm);

  tft.setTextSize(1);
  tft.setTextColor(ST77XX_CYAN, ST77XX_BLACK);
  String date = Time.format(Time.now(), "%a %b %e  %p");
  tft.setCursor((160 - (int)date.length() * 6) / 2, 58);
  tft.print(date);

  // Next reminder
  tft.drawFastHLine(0, 72, 160, ST77XX_WHITE);
  int n = nextPendingIdx();
  tft.setCursor(2, 78);
  if (n < 0) {
    tft.setTextColor(ST77XX_GREEN, ST77XX_BLACK);
    tft.print("No reminders - nice!");
  } else {
    const Reminder &r = store.rem[n];
    tft.setTextColor(ST77XX_YELLOW, ST77XX_BLACK);
    tft.print("Next ");
    tft.print(Time.format((time_t)r.fireAt, "%a %l:%M%p"));
    tft.setTextColor(ST77XX_WHITE, ST77XX_BLACK);
    tft.setCursor(2, 90);
    tft.print(r.cls);
    printWrapped(r.text, 2, 102, 1, 26, 2);
  }
}

void drawList() {
  tft.fillScreen(ST77XX_BLACK);
  drawStatusBar(ST77XX_MAGENTA);
  tft.setTextSize(1);
  int y = 16;
  int shown = 0;
  // Show pending reminders in time order (simple selection, max 8 lines)
  uint32_t after = 0;
  while (shown < 8) {
    int best = -1;
    for (int i = 0; i < MAXREM; i++) {
      const Reminder &r = store.rem[i];
      if (r.state == REM_PENDING && r.fireAt > after && (best < 0 || r.fireAt < store.rem[best].fireAt)) {
        best = i;
      }
    }
    if (best < 0) {
      break;
    }
    const Reminder &r = store.rem[best];
    after = r.fireAt;
    tft.setTextColor(ST77XX_YELLOW, ST77XX_BLACK);
    tft.setCursor(2, y);
    tft.print(Time.format((time_t)r.fireAt, "%a%l:%M"));
    tft.setTextColor(ST77XX_WHITE, ST77XX_BLACK);
    char shortCls[13];
    strlcpy(shortCls, r.cls, sizeof(shortCls));
    tft.print(" ");
    tft.print(shortCls);
    y += 13;
    shown++;
  }
  if (shown == 0) {
    tft.setTextColor(ST77XX_GREEN, ST77XX_BLACK);
    tft.setCursor(2, 50);
    tft.print("Nothing coming up");
  }
}

void drawAlert() {
  if (activeIdx < 0) {
    drawHome();
    return;
  }
  const Reminder &r = store.rem[activeIdx];
  tft.fillScreen(ST77XX_ORANGE);
  tft.setTextColor(ST77XX_BLACK, ST77XX_ORANGE);

  tft.setTextSize(2);
  tft.setCursor(4, 4);
  tft.print("REMINDER");

  // Class name (shrink if long)
  int clsSize = (strlen(r.cls) <= 13) ? 2 : 1;
  tft.setTextSize(clsSize);
  tft.setCursor(4, 26);
  tft.print(r.cls);

  // Reminder text, word wrapped
  tft.setTextColor(ST77XX_BLACK, ST77XX_ORANGE);
  if (strlen(r.text) <= 39) {
    printWrapped(r.text, 4, 48, 2, 13, 3);
  } else {
    printWrapped(r.text, 4, 48, 1, 25, 6);
  }

  tft.fillRect(0, 114, 160, 14, ST77XX_BLACK);
  tft.setTextSize(1);
  tft.setTextColor(ST77XX_WHITE, ST77XX_BLACK);
  tft.setCursor(2, 117);
  tft.print("A/press=Done  B/C=Snooze");
}

// Simple word wrap: maxChars per line at this text size, up to maxLines lines
void printWrapped(const char *text, int x, int y, int size, int maxChars, int maxLines) {
  tft.setTextSize(size);
  int lineH = 8 * size + 2;
  int line = 0;
  const char *p = text;
  char buf[TEXTLEN + 1];
  while (*p && line < maxLines) {
    while (*p == ' ') {
      p++;
    }
    int len = strlen(p);
    int take = len;
    if (len > maxChars) {
      take = maxChars;
      int lastSpace = -1;
      for (int i = 0; i <= maxChars && i < len; i++) {
        if (p[i] == ' ') {
          lastSpace = i;
        }
      }
      if (lastSpace > 0) {
        take = lastSpace;
      }
    }
    if (take > TEXTLEN) {
      take = TEXTLEN;
    }
    memcpy(buf, p, take);
    buf[take] = 0;
    tft.setCursor(x, y + line * lineH);
    tft.print(buf);
    p += take;
    line++;
  }
}

// =====================================================================
//  Cloud event for the phone (Pushover webhook) and the dashboard
// =====================================================================

// Publishes "whizzly/notify" with {"kind","id","cls","txt","t","m"}.
// The Pushover webhook uses t (title) and m (message).
void notify(const char *kind, const Reminder &r) {
  if (!Particle.connected()) {
    return;   // offline: the device still works, the phone just isn't told
  }
  char title[48];
  char msg[TEXTLEN + CLASSLEN + 8];
  snprintf(title, sizeof(title), "Whizzly: %s", kind);
  snprintf(msg, sizeof(msg), "%s - %s", r.cls, r.text);

  char buf[384];
  JSONBufferWriter w(buf, sizeof(buf) - 1);
  w.beginObject();
  w.name("kind").value(kind);
  w.name("id").value((unsigned int)r.id);
  w.name("cls").value(r.cls);
  w.name("txt").value(r.text);
  w.name("t").value(title);
  w.name("m").value(msg);
  w.endObject();
  w.buffer()[std::min(w.bufferSize(), w.dataSize())] = 0;

  Particle.publish("whizzly/notify", buf);
}
