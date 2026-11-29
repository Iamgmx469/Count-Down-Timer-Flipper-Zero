# Countdown Timer (Flipper Zero)

Simple countdown timer for anything, from 5 minutes up to 10 hours.

**Setting the time**
- Up / Down: +/- 5 minutes
- Left / Right: -/+ 1 hour
- OK: start
- Back: exit

**While running**
- OK: pause / resume
- Back: stop (asks you to confirm)
- Progress bar shows the time left
- Double chirp when 1 minute is left
- Screen backlight sleeps as normal to save battery, and wakes at 1 minute left and when the alarm starts (press any button to wake it any time)

**Alarm**
- Beeps, vibrates and flashes until you press OK
- Gets faster and higher pitched if ignored
- Shows how long ago the timer finished

Only works while the app is open.

Files: `application.fam`, `cook_timer.c` and `countdown_icon.png` must sit in the root of the repo.
