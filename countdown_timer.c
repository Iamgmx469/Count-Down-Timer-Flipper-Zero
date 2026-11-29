/*
 * Countdown Timer for Flipper Zero
 *
 * Select screen
 *   Up / Down        : +/- 5 minutes
 *   Left / Right     : -/+ 1 hour
 *   OK               : start (range 5 minutes to 10 hours, 5 minute steps)
 *   Back             : exit
 *
 * While running
 *   OK               : pause / resume
 *   Back             : stop (asks for confirmation)
 *   Progress bar shows the time left
 *   Short double chirp when 1 minute is left
 *   Backlight sleeps normally to save battery; it wakes at 1 minute left
 *   and when the alarm starts
 *
 * Alarm
 *   Beeps, vibrates and flashes until OK is pressed.
 *   It gets faster and higher pitched the longer it is ignored,
 *   and shows how long ago the timer finished.
 *
 * The timer only runs while the app is open.
 */

#include <furi.h>
#include <furi_hal.h>
#include <gui/gui.h>
#include <input/input.h>
#include <notification/notification_messages.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MIN_MINUTES  5
#define MAX_MINUTES  600
#define STEP_MINUTES 5
#define JUMP_MINUTES 60

#define BEEP_VOLUME         1.0f
#define LOOP_TIMEOUT_MS     50
#define HEADSUP_MS          (60UL * 1000UL)

#define BAR_X     14
#define BAR_Y     40
#define BAR_W     100
#define BAR_H     8
#define BAR_INNER 96

typedef enum {
    TimerStateSelect,
    TimerStateRunning,
    TimerStateAlarm,
} TimerState;

typedef struct {
    FuriMutex* mutex;
    FuriMessageQueue* queue;
    ViewPort* view_port;
    Gui* gui;
    NotificationApp* notifications;

    TimerState state;
    uint16_t minutes;

    uint32_t total_ms;
    uint32_t end_tick;
    uint32_t paused_ms;
    uint32_t remaining_ms;
    uint32_t remaining_s;
    uint32_t alarm_start;
    uint32_t overtime_s;

    bool paused;
    bool confirm_stop;
    bool warned;
    bool beep_phase;
    bool speaker_on;
    bool exit;
} CookTimer;

/* ---------- helpers ---------- */

static void format_time(char* buf, size_t size, uint32_t total_s) {
    unsigned long h = total_s / 3600UL;
    unsigned long m = (total_s % 3600UL) / 60UL;
    unsigned long s = total_s % 60UL;
    if(h > 0) {
        snprintf(buf, size, "%lu:%02lu:%02lu", h, m, s);
    } else {
        snprintf(buf, size, "%02lu:%02lu", m, s);
    }
}

static void speaker_set(CookTimer* app, bool on, float freq, bool vibe) {
    if(on) {
        if(!app->speaker_on) {
            if(furi_hal_speaker_acquire(20)) {
                furi_hal_speaker_start(freq, BEEP_VOLUME);
                app->speaker_on = true;
                if(vibe) {
                    notification_message(app->notifications, &sequence_single_vibro);
                }
            }
        }
    } else {
        if(app->speaker_on) {
            furi_hal_speaker_stop();
            furi_hal_speaker_release();
            app->speaker_on = false;
        }
    }
}

/* Wake the screen once; it then goes back to sleep on its normal timeout. */
static void backlight_wake(CookTimer* app) {
    notification_message(app->notifications, &sequence_display_backlight_on);
}

/* Short double chirp: "1 minute left" heads-up. */
static void chirp(CookTimer* app) {
    notification_message(app->notifications, &sequence_single_vibro);
    if(furi_hal_speaker_acquire(20)) {
        for(int i = 0; i < 2; i++) {
            furi_hal_speaker_start(1500.0f, 0.6f);
            furi_delay_ms(100);
            furi_hal_speaker_stop();
            furi_delay_ms(80);
        }
        furi_hal_speaker_release();
    }
}

/* The alarm escalates the longer it is ignored. */
static void alarm_stage(uint32_t overtime_ms, uint32_t* period_ms, float* freq, bool* vibe) {
    if(overtime_ms < 30000UL) {
        *period_ms = 500;
        *freq = 1000.0f;
        *vibe = true;
    } else if(overtime_ms < 60000UL) {
        *period_ms = 300;
        *freq = 1500.0f;
        *vibe = true;
    } else {
        *period_ms = 150;
        *freq = 2000.0f;
        *vibe = false;
    }
}

/* ---------- drawing ---------- */

static void draw_select(Canvas* canvas, CookTimer* app) {
    char buf[24];
    const char* label;

    canvas_set_font(canvas, FontPrimary);
    canvas_draw_str_aligned(canvas, 64, 2, AlignCenter, AlignTop, "Countdown Timer");

    if(app->minutes < 60) {
        snprintf(buf, sizeof(buf), "%u", (unsigned)app->minutes);
        label = "min";
    } else {
        snprintf(buf, sizeof(buf), "%u:%02u", (unsigned)(app->minutes / 60), (unsigned)(app->minutes % 60));
        label = "hr";
    }

    canvas_set_font(canvas, FontBigNumbers);
    canvas_draw_str_aligned(canvas, 46, 30, AlignCenter, AlignCenter, buf);

    canvas_set_font(canvas, FontPrimary);
    canvas_draw_str_aligned(canvas, 82, 32, AlignLeft, AlignCenter, label);

    /* up arrow */
    canvas_draw_line(canvas, 108, 26, 114, 20);
    canvas_draw_line(canvas, 114, 20, 120, 26);
    canvas_draw_line(canvas, 108, 26, 120, 26);
    /* down arrow */
    canvas_draw_line(canvas, 108, 34, 114, 40);
    canvas_draw_line(canvas, 114, 40, 120, 34);
    canvas_draw_line(canvas, 108, 34, 120, 34);

    canvas_set_font(canvas, FontSecondary);
    canvas_draw_str_aligned(canvas, 64, 51, AlignCenter, AlignBottom, "Up/Dn: 5m   L/R: 1h");
    canvas_draw_str_aligned(canvas, 64, 62, AlignCenter, AlignBottom, "OK: Start   Back: Exit");
}

static void draw_running(Canvas* canvas, CookTimer* app) {
    char buf[24];

    if(app->confirm_stop) {
        canvas_set_font(canvas, FontPrimary);
        canvas_draw_str_aligned(canvas, 64, 2, AlignCenter, AlignTop, "Stop the timer?");

        format_time(buf, sizeof(buf), app->remaining_s);
        canvas_set_font(canvas, FontBigNumbers);
        canvas_draw_str_aligned(canvas, 64, 30, AlignCenter, AlignCenter, buf);

        canvas_set_font(canvas, FontSecondary);
        canvas_draw_str_aligned(canvas, 64, 51, AlignCenter, AlignBottom, "OK: Stop timer");
        canvas_draw_str_aligned(canvas, 64, 62, AlignCenter, AlignBottom, "Back: Keep going");
        return;
    }

    canvas_set_font(canvas, FontPrimary);
    canvas_draw_str_aligned(
        canvas, 64, 2, AlignCenter, AlignTop, app->paused ? "Paused" : "Counting down...");

    format_time(buf, sizeof(buf), app->remaining_s);
    canvas_set_font(canvas, FontBigNumbers);
    canvas_draw_str_aligned(canvas, 64, 28, AlignCenter, AlignCenter, buf);

    /* progress bar (time left) */
    canvas_draw_frame(canvas, BAR_X, BAR_Y, BAR_W, BAR_H);
    uint32_t step = app->total_ms / BAR_INNER;
    if(step == 0) step = 1;
    uint32_t fill = app->remaining_ms / step;
    if(fill > BAR_INNER) fill = BAR_INNER;
    if(fill > 0) {
        canvas_draw_box(canvas, BAR_X + 2, BAR_Y + 2, fill, BAR_H - 4);
    }

    canvas_set_font(canvas, FontSecondary);
    canvas_draw_str_aligned(
        canvas,
        64,
        62,
        AlignCenter,
        AlignBottom,
        app->paused ? "OK: Resume  Back: Stop" : "OK: Pause  Back: Stop");
}

static void draw_alarm(Canvas* canvas, CookTimer* app) {
    char tmp[16];
    char buf[32];

    if(app->beep_phase) {
        canvas_draw_box(canvas, 0, 0, 128, 64);
        canvas_set_color(canvas, ColorWhite);
    }

    canvas_set_font(canvas, FontPrimary);
    canvas_draw_str_aligned(canvas, 64, 16, AlignCenter, AlignCenter, "TIME'S UP!");

    canvas_set_font(canvas, FontSecondary);
    canvas_draw_str_aligned(canvas, 64, 32, AlignCenter, AlignCenter, "Press OK to stop");

    format_time(tmp, sizeof(tmp), app->overtime_s);
    snprintf(buf, sizeof(buf), "Over by %s", tmp);
    canvas_draw_str_aligned(canvas, 64, 48, AlignCenter, AlignCenter, buf);
}

static void draw_callback(Canvas* canvas, void* ctx) {
    CookTimer* app = ctx;
    furi_mutex_acquire(app->mutex, FuriWaitForever);

    canvas_clear(canvas);
    canvas_set_color(canvas, ColorBlack);

    if(app->state == TimerStateSelect) {
        draw_select(canvas, app);
    } else if(app->state == TimerStateRunning) {
        draw_running(canvas, app);
    } else {
        draw_alarm(canvas, app);
    }

    furi_mutex_release(app->mutex);
}

static void input_callback(InputEvent* event, void* ctx) {
    CookTimer* app = ctx;
    furi_message_queue_put(app->queue, event, 0);
}

/* ---------- logic ---------- */

static void handle_input(CookTimer* app, InputEvent* event) {
    switch(app->state) {
    case TimerStateSelect:
        if(event->type == InputTypeShort || event->type == InputTypeRepeat) {
            if(event->key == InputKeyUp) {
                if(app->minutes + STEP_MINUTES <= MAX_MINUTES) app->minutes += STEP_MINUTES;
            } else if(event->key == InputKeyDown) {
                if(app->minutes >= MIN_MINUTES + STEP_MINUTES) app->minutes -= STEP_MINUTES;
            } else if(event->key == InputKeyRight) {
                if(app->minutes + JUMP_MINUTES <= MAX_MINUTES) {
                    app->minutes += JUMP_MINUTES;
                } else {
                    app->minutes = MAX_MINUTES;
                }
            } else if(event->key == InputKeyLeft) {
                if(app->minutes >= MIN_MINUTES + JUMP_MINUTES) {
                    app->minutes -= JUMP_MINUTES;
                } else {
                    app->minutes = MIN_MINUTES;
                }
            }
        }
        if(event->type == InputTypeShort) {
            if(event->key == InputKeyOk) {
                uint32_t now = furi_get_tick();
                app->total_ms = (uint32_t)app->minutes * 60U * 1000U;
                app->end_tick = now + app->total_ms;
                app->remaining_ms = app->total_ms;
                app->remaining_s = app->total_ms / 1000U;
                app->paused = false;
                app->confirm_stop = false;
                app->warned = false;
                app->state = TimerStateRunning;
            } else if(event->key == InputKeyBack) {
                app->exit = true;
            }
        }
        break;

    case TimerStateRunning:
        if(event->type != InputTypeShort) break;

        if(app->confirm_stop) {
            if(event->key == InputKeyOk) {
                app->confirm_stop = false;
                app->paused = false;
                app->state = TimerStateSelect;
            } else if(event->key == InputKeyBack) {
                app->confirm_stop = false;
            }
        } else if(event->key == InputKeyOk) {
            uint32_t now = furi_get_tick();
            if(!app->paused) {
                int32_t left = (int32_t)(app->end_tick - now);
                app->paused_ms = (left > 0) ? (uint32_t)left : 0;
                app->paused = true;
            } else {
                app->end_tick = now + app->paused_ms;
                app->paused = false;
            }
        } else if(event->key == InputKeyBack) {
            app->confirm_stop = true;
        }
        break;

    case TimerStateAlarm:
        /* Only OK silences the alarm. Back is ignored on purpose. */
        if((event->type == InputTypeShort || event->type == InputTypeLong) &&
           event->key == InputKeyOk) {
            speaker_set(app, false, 0.0f, false);
            app->state = TimerStateSelect;
        }
        break;
    }
}

static void update_timer(CookTimer* app) {
    uint32_t now = furi_get_tick();

    if(app->state == TimerStateRunning) {
        if(app->paused) {
            app->remaining_ms = app->paused_ms;
        } else {
            int32_t left = (int32_t)(app->end_tick - now);
            if(left <= 0) {
                app->remaining_ms = 0;
                app->confirm_stop = false;
                app->state = TimerStateAlarm;
                app->alarm_start = now;
                backlight_wake(app);
            } else {
                app->remaining_ms = (uint32_t)left;
            }
        }
        app->remaining_s = (app->remaining_ms + 999U) / 1000U;
    }

    if(app->state == TimerStateRunning) {
        if(!app->paused && !app->warned && app->remaining_ms <= HEADSUP_MS) {
            app->warned = true;
            backlight_wake(app);
            chirp(app);
        }
    }

    if(app->state == TimerStateAlarm) {
        uint32_t overtime = now - app->alarm_start;
        uint32_t period = 500;
        float freq = 1000.0f;
        bool vibe = true;
        alarm_stage(overtime, &period, &freq, &vibe);

        app->overtime_s = overtime / 1000U;
        app->beep_phase = ((overtime / period) % 2) == 0;
        speaker_set(app, app->beep_phase, freq, vibe);
    } else if(app->speaker_on) {
        speaker_set(app, false, 0.0f, false);
    }
}

/* ---------- entry point ---------- */

int32_t cook_timer_app(void* p) {
    UNUSED(p);

    CookTimer* app = malloc(sizeof(CookTimer));
    memset(app, 0, sizeof(CookTimer));
    app->state = TimerStateSelect;
    app->minutes = 10;

    app->mutex = furi_mutex_alloc(FuriMutexTypeNormal);
    app->queue = furi_message_queue_alloc(8, sizeof(InputEvent));
    app->notifications = furi_record_open(RECORD_NOTIFICATION);

    app->view_port = view_port_alloc();
    view_port_draw_callback_set(app->view_port, draw_callback, app);
    view_port_input_callback_set(app->view_port, input_callback, app);

    app->gui = furi_record_open(RECORD_GUI);
    gui_add_view_port(app->gui, app->view_port, GuiLayerFullscreen);

    InputEvent event;
    while(!app->exit) {
        FuriStatus status = furi_message_queue_get(app->queue, &event, LOOP_TIMEOUT_MS);

        furi_mutex_acquire(app->mutex, FuriWaitForever);
        if(status == FuriStatusOk) {
            handle_input(app, &event);
        }
        update_timer(app);
        furi_mutex_release(app->mutex);

        view_port_update(app->view_port);
    }

    /* cleanup */
    speaker_set(app, false, 0.0f, false);

    gui_remove_view_port(app->gui, app->view_port);
    furi_record_close(RECORD_GUI);
    furi_record_close(RECORD_NOTIFICATION);
    view_port_free(app->view_port);
    furi_message_queue_free(app->queue);
    furi_mutex_free(app->mutex);
    free(app);

    return 0;
}
