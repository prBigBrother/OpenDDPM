#pragma once
#include <stdint.h>
#include <cJSON.h>
#include <string>

struct MonitorCommand {
    enum Operation { List, Read, BackgroundRead, Write, GetPresets, PutPresets, ApplyPreset, ApplyTarget, State, DiagnosticVcpRead, DiagnosticVcpRequest, DiagnosticVcpReply, DiagnosticVcpInvalidRequest, DiagnosticVcpGuardedRead } operation;
    char request_id[40] = {};
    char serial[64] = {};
    uint8_t code = 0;
    uint16_t value = 0;
    std::string document;
    std::string preset_id;
    uint32_t revision = 0;
    uint32_t input_epoch = 0; // Internal intent generation; never part of the HTTP payload.
};
void controller_start();
cJSON *controller_request(MonitorCommand command, uint32_t timeout_ms = 5000);
void controller_set_publish_callback(void (*callback)(uint8_t code, uint16_t value));
bool controller_enqueue(const MonitorCommand &command, uint32_t timeout_ms = 15000);
void matter_presets_changed();
void matter_preset_finished(const char *id, bool ok);
void web_start();
const char *matter_qr_code();
const char *matter_manual_code();

bool matter_open_pairing();

bool controller_transitioning();
uint32_t controller_input_generation();
// Volatile diagnostic gate. A running transaction may finish; new DDC jobs fail.
void controller_set_ddc_paused(bool paused);
bool controller_ddc_paused();
bool controller_hdmi_quiet();
cJSON *controller_ddc_diagnostics();
cJSON *controller_observation();

// Nonblocking command lifecycle. Acceptance is never physical verification.
cJSON *controller_begin(const MonitorCommand &command,uint32_t timeout_ms=15000);
cJSON *controller_poll(const char *request_id);
bool controller_cancel(const char *request_id);
