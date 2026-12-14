#include "preset_plan.h"
static bool input(uint16_t v) { return v == 15 || v == 17 || v == 25; }
bool preset_state_valid(monitor_state s) {
    bool layout = s.layout == 0 || s.layout == 0x24 || s.layout == 0x2a || s.layout == 0x29 || s.layout == 0x21 || s.layout == 0x22;
    return layout && input(s.main) && input(s.secondary) && (!s.layout || s.main != s.secondary);
}
bool preset_state_matches(monitor_state a, monitor_state b) {
    return a.layout == b.layout && a.main == b.main && (!b.layout || a.secondary == b.secondary);
}
size_t preset_plan(monitor_state s, monitor_state t, preset_write out[4]) {
    if (!preset_state_valid(s) || !preset_state_valid(t)) return SIZE_MAX;
    preset_write all[4]; size_t count = 0, used = 0;
    if (!t.layout) {
        all[count++] = (preset_write){0x60, t.main}; all[count++] = (preset_write){0xe9, 0};
    } else {
        all[count++] = (preset_write){0xe9, t.layout};
        if (s.main == t.secondary) all[count++] = (preset_write){0xe8, t.main};
        all[count++] = (preset_write){0x60, t.main}; all[count++] = (preset_write){0xe8, t.secondary};
    }
    for (size_t i = 0; i < count; ++i) {
        preset_write a = all[i];
        if (a.code == 0xe9) { if (s.layout == a.value) continue; s.layout = a.value; }
        if (a.code == 0x60) { if (s.main == a.value) continue; if (s.secondary == a.value) s.secondary = s.main; s.main = a.value; }
        if (a.code == 0xe8) { if (s.secondary == a.value || s.main == a.value) continue; s.secondary = a.value; }
        out[used++] = a;
    }
    return used;
}
