/*
 * pointstykd — Synaptics HID PointStyk (SYNA30B3 06cb:ce08) TrackPoint + buttons driver
 *
 * Reads Report ID 0x18 (4 bytes: 0x18, buttons, int8 dx, int8 dy) non-exclusively
 * from VoodooI2CHID without interfering with Precision Touchpad (Report ID 0x03).
 */
#include <ApplicationServices/ApplicationServices.h>
#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/hid/IOHIDManager.h>
#include <math.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define PSTK_USER_DATA 0x5053544BLL /* 'PSTK' */

static uint8_t g_report_buf[512];
static double g_speed = 1.45;
static double g_accel = 0.08;
static double g_frac_x = 0.0;
static double g_frac_y = 0.0;
static uint8_t g_prev_buttons = 0;
static CGPoint g_virtual_pos = {0, 0};
static double g_last_event_time = 0.0;
static volatile sig_atomic_t g_running = 1;

static double g_last_down_time[2] = {0.0, 0.0};
static CGPoint g_last_down_pos[2] = {{0, 0}, {0, 0}};
static int64_t g_click_count[2] = {0, 0};
static int64_t g_drag_event_num[3] = {0, 0, 0};
static int64_t g_next_event_num = 1000;

static CGEventSourceRef g_event_src = NULL;
static CFMachPortRef g_event_tap = NULL;
static CFRunLoopTimerRef g_tap_timer = NULL;

static double now_sec(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}

static CGPoint current_cursor(void) {
    CGEventRef ev = CGEventCreate(NULL);
    if (!ev) return CGPointMake(0, 0);
    CGPoint pt = CGEventGetLocation(ev);
    CFRelease(ev);
    return pt;
}

static CGPoint clamp_to_displays(CGPoint cur, CGPoint next) {
    CGDirectDisplayID displays[16];
    uint32_t count = 0;
    if (CGGetActiveDisplayList(16, displays, &count) != kCGErrorSuccess || count == 0) {
        return next;
    }
    for (uint32_t i = 0; i < count; i++) {
        CGRect r = CGDisplayBounds(displays[i]);
        if (next.x >= r.origin.x && next.x < r.origin.x + r.size.width &&
            next.y >= r.origin.y && next.y < r.origin.y + r.size.height) {
            return next;
        }
    }
    CGRect best = CGDisplayBounds(displays[0]);
    for (uint32_t i = 0; i < count; i++) {
        CGRect r = CGDisplayBounds(displays[i]);
        if (cur.x >= r.origin.x && cur.x < r.origin.x + r.size.width &&
            cur.y >= r.origin.y && cur.y < r.origin.y + r.size.height) {
            best = r;
            break;
        }
    }
    if (next.x < best.origin.x) next.x = best.origin.x;
    if (next.x > best.origin.x + best.size.width - 1.0) next.x = best.origin.x + best.size.width - 1.0;
    if (next.y < best.origin.y) next.y = best.origin.y;
    if (next.y > best.origin.y + best.size.height - 1.0) next.y = best.origin.y + best.size.height - 1.0;
    return next;
}

static void post_mouse_event(CGEventType type, CGPoint pos, CGMouseButton btn,
                             int64_t clicks, int64_t event_num, int64_t dx, int64_t dy) {
    CGEventRef ev = CGEventCreateMouseEvent(g_event_src, type, pos, btn);
    if (!ev) return;
    CGEventSetIntegerValueField(ev, kCGEventSourceUserData, PSTK_USER_DATA);
    if (clicks > 0) {
        CGEventSetIntegerValueField(ev, kCGMouseEventClickState, clicks);
    }
    if (event_num > 0) {
        CGEventSetIntegerValueField(ev, kCGMouseEventNumber, event_num);
    }
    if (dx != 0 || dy != 0) {
        CGEventSetIntegerValueField(ev, kCGMouseEventDeltaX, dx);
        CGEventSetIntegerValueField(ev, kCGMouseEventDeltaY, dy);
    }
    CGEventPost(kCGHIDEventTap, ev);
    CFRelease(ev);
}

/*
 * Intercept MouseMoved events from other pointing devices (e.g. Precision Touchpad)
 * and convert them into MouseDragged whenever a physical TrackPoint button is held.
 * That way holding the TrackPoint button + sliding on the Touchpad drags windows,
 * selects text, and moves items smoothly instead of teleporting on release.
 */
static CGEventRef on_event_tap(CGEventTapProxy proxy, CGEventType type,
                               CGEventRef event, void *refcon) {
    (void)proxy; (void)refcon;
    if (type == kCGEventTapDisabledByTimeout || type == kCGEventTapDisabledByUserInput) {
        if (g_event_tap) {
            CGEventTapEnable(g_event_tap, true);
        }
        return event;
    }

    if (CGEventGetIntegerValueField(event, kCGEventSourceUserData) == PSTK_USER_DATA) {
        return event;
    }

    if (type == kCGEventMouseMoved) {
        g_virtual_pos = CGEventGetLocation(event);
        g_last_event_time = now_sec();

        if (g_prev_buttons & 0x01) {
            CGEventSetType(event, kCGEventLeftMouseDragged);
            CGEventSetIntegerValueField(event, kCGMouseEventButtonNumber, kCGMouseButtonLeft);
            CGEventSetIntegerValueField(event, kCGMouseEventNumber, g_drag_event_num[0]);
            CGEventSetIntegerValueField(event, kCGMouseEventClickState, g_click_count[0] > 0 ? g_click_count[0] : 1);
        } else if (g_prev_buttons & 0x02) {
            CGEventSetType(event, kCGEventRightMouseDragged);
            CGEventSetIntegerValueField(event, kCGMouseEventButtonNumber, kCGMouseButtonRight);
            CGEventSetIntegerValueField(event, kCGMouseEventNumber, g_drag_event_num[1]);
            CGEventSetIntegerValueField(event, kCGMouseEventClickState, g_click_count[1] > 0 ? g_click_count[1] : 1);
        } else if (g_prev_buttons & 0x04) {
            CGEventSetType(event, kCGEventOtherMouseDragged);
            CGEventSetIntegerValueField(event, kCGMouseEventButtonNumber, kCGMouseButtonCenter);
            CGEventSetIntegerValueField(event, kCGMouseEventNumber, g_drag_event_num[2]);
            CGEventSetIntegerValueField(event, kCGMouseEventClickState, 1);
        }
    }

    return event;
}

static bool try_install_event_tap(void) {
    if (g_event_tap) return true;
    CGEventMask mask = CGEventMaskBit(kCGEventMouseMoved);
    CFMachPortRef tap = CGEventTapCreate(kCGHIDEventTap,
                                         kCGHeadInsertEventTap,
                                         kCGEventTapOptionDefault,
                                         mask,
                                         on_event_tap,
                                         NULL);
    if (!tap) {
        return false;
    }
    CFRunLoopSourceRef src = CFMachPortCreateRunLoopSource(kCFAllocatorDefault, tap, 0);
    if (!src) {
        CFRelease(tap);
        return false;
    }
    CFRunLoopAddSource(CFRunLoopGetCurrent(), src, kCFRunLoopCommonModes);
    CFRelease(src);
    CGEventTapEnable(tap, true);
    g_event_tap = tap;
    fprintf(stderr, "pointstykd: CGEventTap active (TrackPoint button + Touchpad drag enabled)\n");
    fflush(stderr);
    return true;
}

static void on_tap_retry_timer(CFRunLoopTimerRef timer, void *info) {
    (void)info;
    if (try_install_event_tap()) {
        CFRunLoopTimerInvalidate(timer);
        g_tap_timer = NULL;
    }
}

static void on_report(void *ctx, IOReturn result, void *sender, IOHIDReportType type,
                      uint32_t report_id, uint8_t *report, CFIndex len) {
    (void)ctx; (void)result; (void)sender; (void)type;
    if (report_id != 0x18 || len < 4) return;

    uint8_t buttons = report[1] & 0x07;
    int8_t raw_dx = (int8_t)report[2];
    int8_t raw_dy = (int8_t)report[3];

    if (buttons == g_prev_buttons && raw_dx == 0 && raw_dy == 0) return;

    double t = now_sec();
    /* Re-sync with OS cursor when no button is held and idle > 50 ms
     * (or on first event), otherwise use g_virtual_pos (kept live by both
     * TrackPoint and our Touchpad CGEventTap) to avoid stale-position jumps. */
    CGPoint cur = ((g_prev_buttons == 0 && (t - g_last_event_time > 0.05)) || g_last_event_time == 0.0)
                  ? current_cursor()
                  : g_virtual_pos;
    CGPoint pos = cur;
    int64_t move_x = 0, move_y = 0;

    if (raw_dx != 0 || raw_dy != 0) {
        double mag = hypot((double)raw_dx, (double)raw_dy);
        double gain = g_speed * (1.0 + g_accel * mag);
        g_frac_x += (double)raw_dx * gain;
        g_frac_y += (double)raw_dy * gain;

        move_x = (int64_t)trunc(g_frac_x);
        move_y = (int64_t)trunc(g_frac_y);
        g_frac_x -= (double)move_x;
        g_frac_y -= (double)move_y;

        if (move_x != 0 || move_y != 0) {
            pos = clamp_to_displays(cur, CGPointMake(cur.x + (double)move_x, cur.y + (double)move_y));
        }
    }
    g_virtual_pos = pos;
    g_last_event_time = t;

    uint8_t changed = buttons ^ g_prev_buttons;

    if (changed & 0x01) {
        if (buttons & 0x01) {
            double dt = t - g_last_down_time[0];
            double dist = hypot(pos.x - g_last_down_pos[0].x, pos.y - g_last_down_pos[0].y);
            if (dt <= 0.45 && dist <= 8.0 && g_click_count[0] < 3) {
                g_click_count[0]++;
            } else {
                g_click_count[0] = 1;
            }
            g_last_down_time[0] = t;
            g_last_down_pos[0] = pos;
            g_drag_event_num[0] = ++g_next_event_num;
            post_mouse_event(kCGEventLeftMouseDown, pos, kCGMouseButtonLeft,
                             g_click_count[0], g_drag_event_num[0], 0, 0);
        } else {
            post_mouse_event(kCGEventLeftMouseUp, pos, kCGMouseButtonLeft,
                             g_click_count[0], g_drag_event_num[0], 0, 0);
        }
    }

    if (changed & 0x02) {
        if (buttons & 0x02) {
            double dt = t - g_last_down_time[1];
            double dist = hypot(pos.x - g_last_down_pos[1].x, pos.y - g_last_down_pos[1].y);
            if (dt <= 0.45 && dist <= 8.0 && g_click_count[1] < 2) {
                g_click_count[1]++;
            } else {
                g_click_count[1] = 1;
            }
            g_last_down_time[1] = t;
            g_last_down_pos[1] = pos;
            g_drag_event_num[1] = ++g_next_event_num;
            post_mouse_event(kCGEventRightMouseDown, pos, kCGMouseButtonRight,
                             g_click_count[1], g_drag_event_num[1], 0, 0);
        } else {
            post_mouse_event(kCGEventRightMouseUp, pos, kCGMouseButtonRight,
                             g_click_count[1], g_drag_event_num[1], 0, 0);
        }
    }

    if (changed & 0x04) {
        if (buttons & 0x04) {
            g_drag_event_num[2] = ++g_next_event_num;
            post_mouse_event(kCGEventOtherMouseDown, pos, kCGMouseButtonCenter,
                             1, g_drag_event_num[2], 0, 0);
        } else {
            post_mouse_event(kCGEventOtherMouseUp, pos, kCGMouseButtonCenter,
                             1, g_drag_event_num[2], 0, 0);
        }
    }

    if (move_x != 0 || move_y != 0) {
        CGEventType mtype = kCGEventMouseMoved;
        CGMouseButton mbtn = kCGMouseButtonLeft;
        int64_t clicks = 0;
        int64_t ev_num = 0;
        if (buttons & 0x01) {
            mtype = kCGEventLeftMouseDragged;
            mbtn = kCGMouseButtonLeft;
            clicks = g_click_count[0] > 0 ? g_click_count[0] : 1;
            ev_num = g_drag_event_num[0];
        } else if (buttons & 0x02) {
            mtype = kCGEventRightMouseDragged;
            mbtn = kCGMouseButtonRight;
            clicks = g_click_count[1] > 0 ? g_click_count[1] : 1;
            ev_num = g_drag_event_num[1];
        } else if (buttons & 0x04) {
            mtype = kCGEventOtherMouseDragged;
            mbtn = kCGMouseButtonCenter;
            clicks = 1;
            ev_num = g_drag_event_num[2];
        }
        post_mouse_event(mtype, pos, mbtn, clicks, ev_num, move_x, move_y);
    }

    g_prev_buttons = buttons;
}

static void on_device_matched(void *ctx, IOReturn result, void *sender, IOHIDDeviceRef dev) {
    (void)ctx; (void)result; (void)sender;
    IOHIDDeviceRegisterInputReportCallback(dev, g_report_buf, sizeof(g_report_buf), on_report, NULL);
    fprintf(stderr, "pointstykd: attached to SYNA30B3 (06cb:ce08), speed=%.2f accel=%.2f\n", g_speed, g_accel);
    fflush(stderr);
}

static void on_device_removed(void *ctx, IOReturn result, void *sender, IOHIDDeviceRef dev) {
    (void)ctx; (void)result; (void)sender; (void)dev;
    g_prev_buttons = 0;
    fprintf(stderr, "pointstykd: device detached, waiting for reattach...\n");
    fflush(stderr);
}

static void add_num(CFMutableDictionaryRef d, CFStringRef key, int v) {
    CFNumberRef n = CFNumberCreate(NULL, kCFNumberIntType, &v);
    CFDictionarySetValue(d, key, n);
    CFRelease(n);
}

static void handle_sig(int sig) {
    (void)sig;
    g_running = 0;
    CFRunLoopStop(CFRunLoopGetMain());
}

static void request_permissions(void) {
    if (!CGPreflightListenEventAccess()) {
        fprintf(stderr, "pointstykd: requesting Input Monitoring access...\n");
        fflush(stderr);
        CGRequestListenEventAccess();
    }
    const void *keys[] = { kAXTrustedCheckOptionPrompt };
    const void *vals[] = { kCFBooleanTrue };
    CFDictionaryRef opts = CFDictionaryCreate(NULL, keys, vals, 1,
                                              &kCFTypeDictionaryKeyCallBacks,
                                              &kCFTypeDictionaryValueCallBacks);
    if (!AXIsProcessTrustedWithOptions(opts)) {
        fprintf(stderr, "pointstykd: waiting for Accessibility permission...\n");
        fflush(stderr);
    }
    CFRelease(opts);
}

int main(int argc, char **argv) {
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--speed") == 0 && i + 1 < argc) {
            g_speed = atof(argv[++i]);
        } else if (strcmp(argv[i], "--accel") == 0 && i + 1 < argc) {
            g_accel = atof(argv[++i]);
        }
    }

    signal(SIGINT, handle_sig);
    signal(SIGTERM, handle_sig);

    request_permissions();

    g_event_src = CGEventSourceCreate(kCGEventSourceStateHIDSystemState);

    IOHIDManagerRef mgr = IOHIDManagerCreate(NULL, kIOHIDOptionsTypeNone);
    CFMutableDictionaryRef match = CFDictionaryCreateMutable(
        NULL, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    add_num(match, CFSTR(kIOHIDVendorIDKey), 0x06cb);
    add_num(match, CFSTR(kIOHIDProductIDKey), 0xce08);
    IOHIDManagerSetDeviceMatching(mgr, match);
    CFRelease(match);

    IOHIDManagerRegisterDeviceMatchingCallback(mgr, on_device_matched, NULL);
    IOHIDManagerRegisterDeviceRemovalCallback(mgr, on_device_removed, NULL);
    IOHIDManagerScheduleWithRunLoop(mgr, CFRunLoopGetCurrent(), kCFRunLoopCommonModes);

    while (g_running) {
        IOReturn r = IOHIDManagerOpen(mgr, kIOHIDOptionsTypeNone);
        if (r == kIOReturnSuccess) {
            fprintf(stderr, "pointstykd: IOHIDManagerOpen OK, running!\n");
            fflush(stderr);
            break;
        }
        fprintf(stderr, "pointstykd: waiting for Input Monitoring permission (0x%x)...\n", r);
        fflush(stderr);
        sleep(2);
    }

    if (g_running) {
        if (!try_install_event_tap()) {
            fprintf(stderr, "pointstykd: CGEventTap pending Accessibility permission, retrying every 1s...\n");
            fflush(stderr);
            g_tap_timer = CFRunLoopTimerCreate(kCFAllocatorDefault,
                                               CFAbsoluteTimeGetCurrent() + 1.0,
                                               1.0, 0, 0,
                                               on_tap_retry_timer, NULL);
            if (g_tap_timer) {
                CFRunLoopAddTimer(CFRunLoopGetCurrent(), g_tap_timer, kCFRunLoopCommonModes);
            }
        }
        CFRunLoopRun();
        IOHIDManagerClose(mgr, kIOHIDOptionsTypeNone);
    }
    if (g_tap_timer) {
        CFRunLoopTimerInvalidate(g_tap_timer);
        CFRelease(g_tap_timer);
    }
    if (g_event_tap) {
        CFMachPortInvalidate(g_event_tap);
        CFRelease(g_event_tap);
    }
    if (g_event_src) {
        CFRelease(g_event_src);
    }
    CFRelease(mgr);
    return 0;
}
