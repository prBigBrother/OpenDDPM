#include <stdio.h>
#include <string.h>
#include <inttypes.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "driver/gpio.h"
#include "driver/ledc.h"
#include "driver/usb_serial_jtag.h"
#include "esp_app_desc.h"
#include "esp_psram.h"
#include "esp_rom_crc.h"
#include "esp_flash.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_system.h"
#include "esp_random.h"
#include "esp_private/periph_ctrl.h"
#include "hal/usb_serial_jtag_ll.h"
#include <stdatomic.h>
#include "logic_analyzer_hal.h"

enum { SDA_PIN=8, SCL_PIN=9, MARKER_PIN=10, TEST_PIN=18 };
static SemaphoreHandle_t finished;
static SemaphoreHandle_t armed_sent;
static logic_analyzer_config_t config;
static bool selftest;
static bool compress_capture;
static uint8_t encoded_chunk[1000]; // Single callback; keep off HAL's small task stack.
static atomic_bool usb_failed;
static atomic_uint tx_timeouts;
static uint32_t usb_recoveries, capture_count, boot_nonce;
static int64_t tx_deadline;

static void usb_install(void)
{
    usb_serial_jtag_driver_config_t usb={.tx_buffer_size=8192,.rx_buffer_size=512};
    ESP_ERROR_CHECK(usb_serial_jtag_driver_install(&usb));
}

// Only called by the command task when the capture callback has finished.
// Reset the USB peripheral, not the CPU or any observed GPIO.
static void usb_recover(void)
{
    ESP_ERROR_CHECK(usb_serial_jtag_driver_uninstall());
    const usb_serial_jtag_pull_override_vals_t detached={0};
    usb_serial_jtag_ll_phy_enable_pull_override(&detached);
    vTaskDelay(pdMS_TO_TICKS(500));
    PERIPH_RCC_ATOMIC(){usb_serial_jtag_ll_reset_register();}
    usb_install();
    usb_recoveries++;
    atomic_store(&usb_failed,false);
}

static bool send_bytes(const void *data, size_t length)
{
    const uint8_t *p=data;
    while(length){
        int64_t remaining=tx_deadline-esp_timer_get_time();
        int sent=remaining>0?usb_serial_jtag_write_bytes(p,length>4096?4096:length,
            pdMS_TO_TICKS(remaining>1000000?1000:remaining/1000)):0;
        if(sent<=0){atomic_store(&usb_failed,true);atomic_fetch_add(&tx_timeouts,1);return false;}
        p+=sent;length-=sent;
    }
    return true;
}
static void message(const char *text){send_bytes(text,strlen(text));}

static void captured(uint8_t *data,int samples,int rate,int channels)
{
    // Short captures can complete before the command task sends ARMED.
    // Keep protocol writes and the shared TX deadline ordered across tasks.
    if(xSemaphoreTake(armed_sent,pdMS_TO_TICKS(3000))!=pdTRUE)esp_restart();
    // A total transfer deadline also bounds partial-progress/disconnected hosts.
    tx_deadline=esp_timer_get_time()+30000000;
    if(!samples){message("{\"event\":\"error\",\"error\":\"capture_timeout\"}\n");}
    else {
        char header[256];
        uint32_t crc=esp_rom_crc32_le(0,data,samples);
        uint32_t runs=1;
        if(compress_capture)for(int i=1;i<samples;++i)runs+=data[i]!=data[i-1];
        bool rle=compress_capture&&runs*5u<(unsigned)samples;
        snprintf(header,sizeof header,"{\"event\":\"data\",\"samples\":%d,\"sampleRate\":%d,\"channels\":%d,\"crc32\":%" PRIu32 ",\"selftest\":%s,\"encoding\":\"%s\",\"bytes\":%u}\n",
                 samples,rate,channels,crc,selftest?"true":"false",rle?"rle32le":"raw",(unsigned)(rle?runs*5u:(unsigned)samples));
        bool sent=send_bytes(header,strlen(header));
        if(sent&&rle){
            uint8_t *chunk=encoded_chunk;size_t used=0;int begin=0;
            for(int i=1;i<=samples&&sent;++i){
                if(i<samples&&data[i]==data[begin])continue;
                uint32_t length=i-begin;
                chunk[used++]=length;chunk[used++]=length>>8;chunk[used++]=length>>16;chunk[used++]=length>>24;
                chunk[used++]=data[begin];begin=i;
                if(used==sizeof encoded_chunk){sent=send_bytes(chunk,used);used=0;}
            }
            if(sent&&used)sent=send_bytes(chunk,used);
        }else if(sent)sent=send_bytes(data,samples);
        if(sent)
            message("\n{\"event\":\"done\"}\n");
    }
    if(usb_serial_jtag_wait_tx_done(pdMS_TO_TICKS(2000))!=ESP_OK){
        atomic_store(&usb_failed,true);atomic_fetch_add(&tx_timeouts,1);
    }
    xSemaphoreGive(finished);
}

static void test_source(bool enabled)
{
    if(enabled){
        const ledc_timer_config_t timer={.speed_mode=LEDC_LOW_SPEED_MODE,.duty_resolution=LEDC_TIMER_4_BIT,
            .timer_num=LEDC_TIMER_0,.freq_hz=100000,.clk_cfg=LEDC_AUTO_CLK};
        ESP_ERROR_CHECK(ledc_timer_config(&timer));
        const ledc_channel_config_t channel={.gpio_num=TEST_PIN,.speed_mode=LEDC_LOW_SPEED_MODE,
            .channel=LEDC_CHANNEL_0,.intr_type=LEDC_INTR_DISABLE,.timer_sel=LEDC_TIMER_0,.duty=8,.hpoint=0};
        ESP_ERROR_CHECK(ledc_channel_config(&channel));
    } else {
        ledc_stop(LEDC_LOW_SPEED_MODE,LEDC_CHANNEL_0,0);
        gpio_reset_pin(TEST_PIN);
        gpio_set_direction(TEST_PIN,GPIO_MODE_INPUT);
        gpio_set_pull_mode(TEST_PIN,GPIO_FLOATING);
    }
}

static void info(void)
{
    uint32_t flash=0;esp_flash_get_size(NULL,&flash);
    tx_deadline=esp_timer_get_time()+2000000;
    char text[512];snprintf(text,sizeof text,
        "{\"event\":\"info\",\"device\":\"OpenDDPM DDC Analyzer\",\"version\":\"%s\",\"flashBytes\":%" PRIu32 ",\"psramBytes\":%u,\"sdaGPIO\":8,\"sclGPIO\":9,\"markerGPIO\":10,\"clockGPIO\":16,\"testGPIO\":18,\"bootNonce\":%" PRIu32 ",\"uptimeMs\":%" PRIu64 ",\"resetReason\":%d,\"captures\":%" PRIu32 ",\"usbRecoveries\":%" PRIu32 ",\"txTimeouts\":%u}\n",
        esp_app_get_description()->version,flash,(unsigned)esp_psram_get_size(),boot_nonce,
        (uint64_t)(esp_timer_get_time()/1000),esp_reset_reason(),capture_count,usb_recoveries,atomic_load(&tx_timeouts));message(text);
    if(usb_serial_jtag_wait_tx_done(pdMS_TO_TICKS(1000))==ESP_OK)atomic_store(&usb_failed,false);
    else {atomic_store(&usb_failed,true);atomic_fetch_add(&tx_timeouts,1);}
}

static void capture(int samples,int rate,int trigger,bool test)
{
    tx_deadline=esp_timer_get_time()+2000000;
    // Fixed input pins only: no caller can route our clock to a DDC input.
    if(samples<1024||samples>4000000||samples%32||
       (rate!=1000000&&rate!=2000000&&rate!=5000000)||trigger<0||trigger>2){
        message("{\"event\":\"error\",\"error\":\"invalid_parameters\"}\n");return;
    }
    selftest=test;
    if(test)test_source(true);
    memset(&config,0,sizeof config);
    for(int i=0;i<16;i++)config.pin[i]=-1;
    config.pin[0]=test?TEST_PIN:SDA_PIN;
    config.pin[1]=test?TEST_PIN:SCL_PIN;
    config.pin[2]=test?-1:MARKER_PIN;
    config.pin_trigger=trigger==1?SDA_PIN:trigger==2?MARKER_PIN:-1;
    config.trigger_edge=trigger==1?GPIO_INTR_NEGEDGE:GPIO_INTR_POSEDGE;
    config.number_of_samples=samples;config.sample_rate=rate;config.number_channels=8;
    config.samples_to_psram=1;config.meashure_timeout=pdMS_TO_TICKS(10000);
    config.logic_analyzer_cb=captured;
    esp_err_t result=start_logic_analyzer(&config);
    if(result==ESP_OK){
        message("{\"event\":\"armed\"}\n");
        xSemaphoreGive(armed_sent);
        // Callback includes the bounded USB transfer. HAL frees its DMA buffer
        // after the callback returns. Don't start another job during cleanup.
        if(xSemaphoreTake(finished,pdMS_TO_TICKS(45000))!=pdTRUE)esp_restart();
        vTaskDelay(pdMS_TO_TICKS(20));
        capture_count++;
    }else{
        char error[96];snprintf(error,sizeof error,"{\"event\":\"error\",\"error\":\"%s\"}\n",esp_err_to_name(result));message(error);
    }
    if(test)test_source(false);
    gpio_intr_disable(SDA_PIN);gpio_intr_disable(MARKER_PIN);
}

void app_main(void)
{
    esp_log_level_set("*",ESP_LOG_NONE);
    const gpio_config_t inputs={.pin_bit_mask=(1ULL<<SDA_PIN)|(1ULL<<SCL_PIN)|(1ULL<<MARKER_PIN)|(1ULL<<TEST_PIN),
        .mode=GPIO_MODE_INPUT,.pull_up_en=GPIO_PULLUP_DISABLE,.pull_down_en=GPIO_PULLDOWN_DISABLE,.intr_type=GPIO_INTR_DISABLE};
    ESP_ERROR_CHECK(gpio_config(&inputs));
    boot_nonce=esp_random();
    usb_install();
    finished=xSemaphoreCreateBinary();armed_sent=xSemaphoreCreateBinary();assert(finished&&armed_sent);
    info();
    char line[96];size_t used=0;bool overflow=false;
    int64_t last_probe=esp_timer_get_time(),last_recovery=0,last_command=0;
    for(;;){
        int64_t now=esp_timer_get_time();
        if(atomic_load(&usb_failed)&&now-last_recovery>10000000){
            usb_recover();used=0;overflow=false;last_recovery=esp_timer_get_time();last_command=0;last_probe=last_recovery;
        }
        if(now-last_probe>3000000 && (now<10000000 || (last_command&&now-last_command<10000000))){
            // Blank protocol lines are ignored by the host. Verify delivery,
            // not just queue acceptance or the USB SOF/connected flag.
            tx_deadline=esp_timer_get_time()+1000000;message("\n");
            if(usb_serial_jtag_wait_tx_done(pdMS_TO_TICKS(1000))!=ESP_OK){
                atomic_store(&usb_failed,true);atomic_fetch_add(&tx_timeouts,1);
            }
            last_probe=esp_timer_get_time();
        }
        char c;if(usb_serial_jtag_read_bytes(&c,1,pdMS_TO_TICKS(100))!=1)continue;
        if(c=='\r')continue;
        if(c!='\n'){if(used<sizeof line-1)line[used++]=c;else overflow=true;continue;}
        line[used]=0;used=0;
        last_command=esp_timer_get_time();
        tx_deadline=esp_timer_get_time()+2000000;
        if(overflow){overflow=false;message("{\"event\":\"error\",\"error\":\"line_too_long\"}\n");continue;}
        int samples=0,rate=0,trigger=0;char extra;
        compress_capture=false;
        if(!strcmp(line,"info"))info();
        else if(!strcmp(line,"usb_reconnect")){
            message("{\"event\":\"reconnecting\"}\n");
            usb_serial_jtag_wait_tx_done(pdMS_TO_TICKS(1000));
            usb_recover();last_recovery=esp_timer_get_time();last_command=0;last_probe=last_recovery;
        }
        else if(sscanf(line,"capture %d %d %d %c",&samples,&rate,&trigger,&extra)==3)capture(samples,rate,trigger,false);
        else if(sscanf(line,"capture_rle %d %d %d %c",&samples,&rate,&trigger,&extra)==3){compress_capture=true;capture(samples,rate,trigger,false);}
        else if(sscanf(line,"selftest %d %d %c",&samples,&rate,&extra)==2)capture(samples,rate,0,true);
        else if(sscanf(line,"selftest_rle %d %d %c",&samples,&rate,&extra)==2){compress_capture=true;capture(samples,rate,0,true);}
        else message("{\"event\":\"error\",\"error\":\"unknown_command\"}\n");
    }
}
