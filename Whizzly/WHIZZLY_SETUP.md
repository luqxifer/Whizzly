# Whizzly

A pocketable reminder device for a student with ADHD. Reminders are tied to a class on her
ChargerHub schedule. Each one buzzes in the **first or last minute of that class**, which is
usually the moment to "turn in the homework you already finished."

Author: Luke Reilly (IoT20, CNM)

## What's in this folder

| Path | What it is |
|---|---|
| `src/Whizzly.cpp` | Boron firmware |
| `project.properties` | Particle project file with the library list |
| `credentials.h.example` | Template only. The firmware needs no secrets (see the file) |
| `gitignore-additions.txt` | Lines to add to the repo's `.gitignore` |
| `dashboard/Code.gs`, `dashboard/Index.html`, `dashboard/appsscript.json` | Google Apps Script web app (the "online dashboard") |
| `particle-console/pushover-webhook.json` | Particle webhook that sends phone alerts through Pushover |
| `WIRING.md` | Every wire, the motor driver and the buzzer |
| `tools/compile_check.sh` | How the firmware was test-compiled on the box |

## How a reminder gets from the dashboard to her pocket

```
ChargerHub calendar feed
   │ (already subscribed in Google Calendar as "All Classes")
   ▼
Apps Script web app (dashboard)
   - lists the next 14 days of class meetings
   - you pick: class -> meeting -> first/last minute -> text
   - fire time = start + 10 s   or   end - 50 s   (UTC epoch seconds)
   │  POST https://api.particle.io/v1/devices/<device>/addRem
   │  arg = {"id":101,"at":1796351358,"end":1796351408,"cls":"Biology","txt":"Turn in lab report"}
   ▼
Boron "addRem" Particle.function
   - saves it in EEPROM (16 slots, survives resets and dead batteries)
   - checks every second; fires on its own, no signal needed
   ▼
Vibrate + beep + REMINDER screen  ──►  A / joystick press = Done,  B or C = Snooze 3 min
   │
   └─ Particle.publish("whizzly/notify")  ──►  webhook  ──►  Pushover on your phone (optional)
```

Why this design:

* **The dashboard does the schedule math.** ChargerHub uses a rotating Day 1 to Day 8 block
  schedule, so "Biology" isn't at the same time every day. The Apps Script reads the real
  meetings from the calendar, so the Boron only has to store "buzz at this exact time."
* **The device stores reminders and fires them offline.** One Particle.function call
  delivers each reminder. After that, a school basement with no LTE doesn't matter.
* **Resending is safe.** Each reminder has an id. Sending the same id again updates it
  instead of making a copy. If the Boron is offline, the dashboard marks the reminder
  `queued`, and a 10-minute timer trigger keeps retrying.
* **The dashboard can see the device's state.** The `upcoming` Particle.variable shows which
  reminders are on the device and whether each one is waiting, ringing, done or missed.

## Device behavior

| Situation | What happens |
|---|---|
| Idle | Big clock (America/Denver, DST handled), next reminder, LTE status, battery %. Backlight turns off after 20 s |
| Joystick down/right, or B | List of upcoming reminders |
| Joystick up/left, or A | Back to the clock |
| Reminder fires | Orange REMINDER screen with class and text. 3 buzz+beep pulses, repeated every 30 s up to 4 times, then quiet but still on screen |
| A or joystick press | **Done.** Sends Pushover "Whizzly: done" |
| B or C | **Snooze** 3 minutes |
| Other joystick direction | Silences the current buzz, keeps the screen up |
| Nobody responds | Stays up until 10 min after the class ends, then marked **missed** |
| Device was off during the window | Marked missed when it comes back (also sent to Pushover if online) |

Cloud API on the device:

| Name | Type | Use |
|---|---|---|
| `addRem` | function | JSON `{"id","at","end","cls","txt"}`. Returns the slot (0 to 15), or -1 bad JSON, -2 missing id/time, -3 already over, -4 full |
| `delRem` | function | `"101"` deletes id 101, `"all"` clears everything. Returns how many were removed |
| `testRem` | function | Fires a test alert now. The argument is optional text |
| `upcoming` | variable | `[[id,fireAt,state],...]`, where state 1=waiting, 2=ringing, 3=done, 4=missed |
| `whizzly/notify` | event | `{"kind","id","cls","txt","t","m"}`, where kind = fired / done / snoozed / missed |

Time: `Particle.syncTime()` runs on connect and then once a day. The time zone is set to
UTC-7, and the firmware works out US daylight saving itself (second Sunday of March to
first Sunday of November) and calls `Time.beginDST()` / `Time.endDST()`. Reminders are stored in UTC,
so DST can never move them. **Limit:** after a full power loss (battery unplugged or dead),
the Boron needs signal once to get the time back. Until then the screen says "Waiting for
the clock," and reminders that come due are held. Normal resets keep the time.

## Setup

### 1. Wire it
Follow `WIRING.md`. Check the ICSP note for the SPI pins.

### 2. Firmware (Particle Workbench)
1. Back up your current `src/Whizzly.cpp` first, then copy in `src/Whizzly.cpp` and
   `project.properties` from here.
2. Add the lines in `gitignore-additions.txt` to `.gitignore`.
3. **In VS Code, reload the files from disk**, or close and reopen them.
4. Run `Particle: Configure Project for Device` and pick **boron**, **6.4.1**, and the
   Boron's device name. Your Workbench target is currently set to **Wiggy**. Make sure
   that's the Boron and not some other device.
5. Libraries: `project.properties` lists them all, and the cloud compile pulls them
   automatically. For a local compile, run `Particle: Install Library` for each one:
   * `Adafruit_ST7735_RK` 1.10.4 (TFT driver)
   * `Adafruit_GFX_RK` 1.11.10 (graphics; needed by ST7735_RK)
   * `Adafruit_BusIO_RK` 1.16.1 (needed by GFX_RK)
   * `Adafruit_Seesaw` 0.0.6 (Particle port; includes `Adafruit_TFTShield18`)
6. Compile. Flash when you're ready.
7. Test: in console.particle.io, open the device and call `testRem`. It should buzz and
   show "Test reminder." Press A.

The compile gives one warning, `SYSTEM_THREAD(ENABLED)` is default since 6.2.0. It's
harmless. The line is kept to match the class template.

### 3. Dashboard (Google Apps Script), about 10 minutes
1. Go to script.google.com while signed in as the Google account that has the "All
   Classes" calendar. Choose **New project** and name it "Whizzly Dashboard."
2. Paste `Code.gs` into `Code.gs`. Choose **+ > HTML**, name it `Index`, and paste
   `Index.html`.
3. In Project Settings, tick "Show appsscript.json" and paste in `appsscript.json`. This
   sets the America/Denver time zone and limits the scopes to reading your calendar.
4. In Project Settings, under **Script Properties**, add:
   * `PARTICLE_TOKEN` = a Particle access token. Make one in a terminal with
     `particle login` and then `particle token create --never-expires`. Treat it like a
     password. You can revoke it with `particle token revoke <token>`.
   * `PARTICLE_DEVICE` = the Boron's device name or device ID.
   * (optional) `CLASS_CALENDAR_NAME` = `All Classes` (the default).
5. Choose `installTrigger` in the function menu and click **Run** once. Approve the
   permissions. This starts the 10-minute retry timer.
6. Choose **Deploy > New deployment > Web app**, with Execute as **Me** and access set to
   **Only myself**. Open the URL and bookmark it on your phone.
7. Pick a class, a meeting, first or last minute, and type the reminder. Click **Add
   reminder**. The table shows `sent` / `queued` and what the device says.

The token stays in Script Properties on Google's side and never reaches the web page.

### 4. Pushover phone alerts (optional)
1. Go to console.particle.io, then **Integrations > Add new integration > Webhook**, and
   switch to **Custom template**.
2. Paste `particle-console/pushover-webhook.json`. Replace `PUT_PUSHOVER_APP_TOKEN_HERE`
   and `PUT_PUSHOVER_USER_KEY_HERE` with your real Pushover app token and user key.
3. Click **Create webhook**. Then call `testRem` to get a "Whizzly: fired" push, and press
   A to get "Whizzly: done."
4. Too many pushes? The webhook fires for every `whizzly/notify` event (fired, done,
   snoozed, missed). Phone alerts need signal at that moment. The buzz on the device
   doesn't.

## Things to know
* The device holds 16 reminders. Done and missed ones clear themselves after a day.
* Reminder text is capped at 63 characters and class names at 23. The dashboard enforces
  this.
* If the school changes the schedule after you've sent a reminder, delete it on the
  dashboard and add it again.
* The microSD slot isn't used yet. Its CS pin is held HIGH so it stays off the SPI bus.
* The GitHub Action uses `actions/upload-artifact@v3`, which GitHub deprecated. Bump it to
  `@v4`.
