#pragma once

void silent_hdmi_start();
bool silent_hdmi_enabled();
// Persist before publishing the new state. A failure leaves the old state active.
const char *silent_hdmi_configure(bool enabled);
