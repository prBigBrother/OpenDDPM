#include <cassert>
#include <cstdio>
#include <cstdint>
#include "nvs.h"
constexpr int NVS_READONLY=1;
static bool stored=false, fail_set=false, fail_commit=false;
static uint8_t saved=0, pending=0;
esp_err_t nvs_open(const char*,int,nvs_handle_t *h){*h=1;return ESP_OK;}
esp_err_t nvs_get_u8(nvs_handle_t,const char*,uint8_t *v){*v=saved;return stored?ESP_OK:1;}
esp_err_t nvs_set_u8(nvs_handle_t,const char*,uint8_t v){pending=v;return fail_set?1:ESP_OK;}
esp_err_t nvs_commit(nvs_handle_t){if(fail_commit)return 1;saved=pending;stored=true;return ESP_OK;}
void nvs_close(nvs_handle_t){}
#include "../../firmware/monitor-controller/controller/main/hdmi_settings.cpp"
int main(){
 silent_hdmi_start();assert(!silent_hdmi_enabled());
 assert(!silent_hdmi_configure(true)&&silent_hdmi_enabled());
 enabled=false;silent_hdmi_start();assert(silent_hdmi_enabled());
 fail_set=true;assert(silent_hdmi_configure(false)&&silent_hdmi_enabled());fail_set=false;
 fail_commit=true;assert(silent_hdmi_configure(false)&&silent_hdmi_enabled());fail_commit=false;
 assert(!silent_hdmi_configure(false)&&!silent_hdmi_enabled());
 enabled=true;silent_hdmi_start();assert(!silent_hdmi_enabled());
 saved=9;silent_hdmi_start();assert(!silent_hdmi_enabled());
 puts("PASS: Silent HDMI persists across restart; failed writes/commit preserve confirmed state");
}
