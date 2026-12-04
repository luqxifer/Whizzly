/*
 * Project: Whizzly Dashboard (Google Apps Script web app)
 * Author: Luke Reilly
 * Date: 12/03/2026
 * Description: Reads the ChargerHub class schedule (the "All Classes" calendar
 *              subscribed in Google Calendar), lets you pick a class meeting and
 *              type a reminder, works out the fire time (first or last minute of
 *              that class) and sends it to the Boron's "addRem" Particle.function.
 *              If the Boron is offline, the reminder is queued and a timer
 *              trigger re-sends it every 10 minutes until the Boron accepts it.
 *
 * Script Properties (Project Settings > Script Properties) - NEVER put these in code:
 *   PARTICLE_TOKEN       a Particle access token            (required)
 *   PARTICLE_DEVICE      the Boron's device name or ID        (required)
 *   CLASS_CALENDAR_NAME  calendar to read, default "All Classes"
 */

// ---------- Settings ----------
const DAYS_AHEAD = 14;                        // how far ahead to list class meetings
const FIRST_MINUTE_OFFSET_SEC = 10;           // "first minute" fires 10 s after class starts
const LAST_MINUTE_OFFSET_SEC = 50;            // "last minute" fires 50 s before class ends
const SKIP_TITLES = ['Adviser Comment'];      // calendar entries that aren't real classes
const MAX_TEXT = 63;                          // device stores 63 chars of text
const MAX_CLASS = 23;                         // and 23 chars of class name

// ---------- Web app ----------
function doGet() {
  return HtmlService.createHtmlOutputFromFile('Index')
    .setTitle('Whizzly Reminders')
    .addMetaTag('viewport', 'width=device-width, initial-scale=1');
}

function props_() {
  return PropertiesService.getScriptProperties();
}

function classCalendar_() {
  const name = props_().getProperty('CLASS_CALENDAR_NAME') || 'All Classes';
  const cals = CalendarApp.getCalendarsByName(name);
  if (!cals || cals.length === 0) {
    throw new Error('Calendar "' + name + '" not found. Is the ChargerHub feed subscribed?');
  }
  return cals[0];
}

// Upcoming class meetings, for the dropdowns. Times are sent as epoch ms.
function getClassMeetings() {
  const now = new Date();
  const end = new Date(now.getTime() + DAYS_AHEAD * 24 * 3600 * 1000);
  const tz = Session.getScriptTimeZone();      // set the project to America/Denver
  return classCalendar_().getEvents(now, end)
    .filter(function (e) { return !e.isAllDayEvent() && SKIP_TITLES.indexOf(e.getTitle()) < 0; })
    .filter(function (e) { return e.getEndTime().getTime() > now.getTime(); })
    .map(function (e) {
      const s = e.getStartTime(), f = e.getEndTime();
      return {
        title: e.getTitle(),
        start: s.getTime(),
        end: f.getTime(),
        room: e.getLocation() || '',
        label: Utilities.formatDate(s, tz, 'EEE MMM d, h:mm a') + ' - ' +
               Utilities.formatDate(f, tz, 'h:mm a') +
               (e.getLocation() ? '  (' + e.getLocation() + ')' : '')
      };
    });
}

// ---------- Reminder list (kept in Script Properties) ----------
function loadReminders_() {
  const raw = props_().getProperty('REMINDERS');
  return raw ? JSON.parse(raw) : [];
}

function saveReminders_(list) {
  // forget anything that ended more than 2 days ago so the property stays small
  const cutoff = Date.now() - 2 * 24 * 3600 * 1000;
  list = list.filter(function (r) { return r.endSec * 1000 > cutoff && r.status !== 'deleted'; });
  props_().setProperty('REMINDERS', JSON.stringify(list));
}

function nextId_() {
  const p = props_();
  const id = Number(p.getProperty('NEXT_ID') || 100);   // id 1 is used by the device test
  p.setProperty('NEXT_ID', String(id + 1));
  return id;
}

// Called from the form. form = {title, start, end, which: 'first'|'last', text}
function addReminder(form) {
  const text = String(form.text || '').trim().substring(0, MAX_TEXT);
  if (!text) throw new Error('Type what the reminder should say.');
  const start = Number(form.start), end = Number(form.end);
  const fireMs = form.which === 'last'
    ? end - LAST_MINUTE_OFFSET_SEC * 1000
    : start + FIRST_MINUTE_OFFSET_SEC * 1000;
  if (fireMs < Date.now()) throw new Error('That class minute has already passed.');

  const lock = LockService.getScriptLock();
  lock.waitLock(20000);
  try {
    const r = {
      id: nextId_(),
      cls: String(form.title).substring(0, MAX_CLASS),
      txt: text,
      which: form.which === 'last' ? 'last' : 'first',
      at: Math.floor(fireMs / 1000),          // epoch seconds (UTC) - the device fires on this
      endSec: Math.floor(end / 1000),         // class end, epoch seconds
      status: 'queued',
      note: ''
    };
    const list = loadReminders_();
    list.push(r);
    sendOne_(r);                               // try right away
    saveReminders_(list);
    return listReminders();
  } finally {
    lock.releaseLock();
  }
}

// Sends one reminder to the Boron. Updates r.status / r.note in place.
function sendOne_(r) {
  const arg = JSON.stringify({
    id: r.id,
    at: r.at,
    end: r.endSec,
    cls: r.cls,
    txt: r.txt
  });
  const res = callFunction_('addRem', arg);
  if (res.ok && res.value >= 0) {
    r.status = 'sent';
    r.note = 'on device (slot ' + res.value + ')';
  } else if (res.ok) {
    r.status = 'error';
    r.note = { '-1': 'bad JSON', '-2': 'missing id/time', '-3': 'already over', '-4': 'device full (16)' }[String(res.value)] || ('device said ' + res.value);
  } else {
    r.status = 'queued';
    r.note = res.error;                        // usually "device offline" - trigger will retry
  }
}

// POST to https://api.particle.io/v1/devices/<device>/<fn>
function callFunction_(fn, arg) {
  const token = props_().getProperty('PARTICLE_TOKEN');
  const device = props_().getProperty('PARTICLE_DEVICE');
  if (!token || !device) return { ok: false, error: 'Set PARTICLE_TOKEN and PARTICLE_DEVICE in Script Properties' };
  const resp = UrlFetchApp.fetch(
    'https://api.particle.io/v1/devices/' + encodeURIComponent(device) + '/' + fn, {
      method: 'post',
      headers: { Authorization: 'Bearer ' + token },
      payload: { arg: arg },
      muteHttpExceptions: true
    });
  const code = resp.getResponseCode();
  let body = {};
  try { body = JSON.parse(resp.getContentText()); } catch (e) { /* not JSON */ }
  if (code === 200 && typeof body.return_value === 'number') {
    return { ok: true, value: body.return_value };
  }
  return { ok: false, error: (body.error || ('HTTP ' + code)) };
}

// Reads the Boron's "upcoming" variable: [[id, fireAt, state], ...]
function deviceState_() {
  const token = props_().getProperty('PARTICLE_TOKEN');
  const device = props_().getProperty('PARTICLE_DEVICE');
  if (!token || !device) return null;
  const resp = UrlFetchApp.fetch(
    'https://api.particle.io/v1/devices/' + encodeURIComponent(device) + '/upcoming', {
      headers: { Authorization: 'Bearer ' + token },
      muteHttpExceptions: true
    });
  if (resp.getResponseCode() !== 200) return null;
  try {
    const rows = JSON.parse(JSON.parse(resp.getContentText()).result);
    const map = {};
    rows.forEach(function (row) { map[row[0]] = row[2]; });
    return map;
  } catch (e) {
    return null;
  }
}

// For the page: reminders + what the device says about each one
function listReminders() {
  const tz = Session.getScriptTimeZone();
  const dev = deviceState_();
  const names = { 1: 'waiting on device', 2: 'ringing now', 3: 'DONE', 4: 'missed' };
  return loadReminders_()
    .sort(function (a, b) { return a.at - b.at; })
    .map(function (r) {
      let deviceSays = dev === null ? 'device offline' : (dev[r.id] ? names[dev[r.id]] : 'not on device');
      return {
        id: r.id,
        cls: r.cls,
        txt: r.txt,
        which: r.which,
        when: Utilities.formatDate(new Date(r.at * 1000), tz, 'EEE MMM d, h:mm:ss a'),
        status: r.status,
        note: r.note,
        device: deviceSays
      };
    });
}

function deleteReminder(id) {
  const lock = LockService.getScriptLock();
  lock.waitLock(20000);
  try {
    const list = loadReminders_();
    list.forEach(function (r) { if (r.id === Number(id)) r.status = 'deleted'; });
    callFunction_('delRem', String(id));       // ok if this fails; device forgets it after 1 day anyway
    saveReminders_(list);
  } finally {
    lock.releaseLock();
  }
  return listReminders();
}

function sendTestAlert() {
  const res = callFunction_('testRem', 'Test from the dashboard');
  return res.ok ? 'Test sent (slot ' + res.value + ')' : ('Could not reach Whizzly: ' + res.error);
}

// ---------- Timer: re-send anything still queued ----------
function retryQueued() {
  const lock = LockService.getScriptLock();
  if (!lock.tryLock(5000)) return;
  try {
    const list = loadReminders_();
    const nowSec = Date.now() / 1000;
    list.forEach(function (r) {
      if (r.status === 'queued' && r.at > nowSec - 600) sendOne_(r);
    });
    saveReminders_(list);
  } finally {
    lock.releaseLock();
  }
}

// Run this ONCE from the editor (Run > installTrigger) to start the 10-minute retry timer
function installTrigger() {
  ScriptApp.getProjectTriggers().forEach(function (t) {
    if (t.getHandlerFunction() === 'retryQueued') ScriptApp.deleteTrigger(t);
  });
  ScriptApp.newTrigger('retryQueued').timeBased().everyMinutes(10).create();
}
