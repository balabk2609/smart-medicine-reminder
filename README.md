
# Smart Medicine Reminder with Voice Alert & Dose Confirmation

An embedded IoT-adjacent system that reminds patients to take medicine on
schedule, confirms whether the dose was actually taken using an IR sensor,
and announces reminders using a voice module — instead of just a plain
buzzer.

## Why this project

Most basic medicine reminders only beep at a set time. This project goes
further:
- **Voice announcement** of which medicine slot is due (via DFPlayer Mini)
- **Automatic dose confirmation** using an IR break-beam sensor — the system
  knows if the patient actually reached into the compartment, not just that
  the alarm went off
- **Escalation + timeout logic** — if the dose isn't confirmed within 5
  minutes, it's logged as missed instead of buzzing forever or silently
  giving up

## Hardware

| Component | Purpose |
|---|---|
| ESP32 Dev Board (WROOM-32) | Main microcontroller |
| DS3231 RTC module | Accurate real-time clock for scheduling |
| 16x2 I2C LCD | Status display |
| DFPlayer Mini + micro SD + speaker | Voice prompts |
| IR break-beam sensor | Detects pill compartment access |
| Buzzer + LED | Visual/audio alert |
| 4x push buttons | Set reminder times per slot |

## Wiring Overview