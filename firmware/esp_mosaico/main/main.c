#include <stdio.h>
#include <inttypes.h>
#include <stdatomic.h>
#include "esp_chip_info.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "esp_system.h"
#include "esp_vfs.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "tinyusb.h"
#include "tinyusb_default_config.h"
#include "tinyusb_cdc_acm.h"
#include "soc/lp_system_reg.h"
#include "oft_board.h"
#include "oft_ble.h"
#include "oft_network.h"
#include "oft_udp.h"
#include "oft_rx_queue.h"
#include "oft_motion.h"
#include "oft_ui.h"
#include "oft_touch.h"
#include "oft_peripherals.h"
#include "oft_gauge.h"
#include "oft_video.h"
#include "tusb.h"
#include "unity.h"
#include <string.h>

void setUp(void) {}
void tearDown(void) {}
void oft_protocol_run_selftests(void);
esp_err_t oft_network_stop_status(bool arm);
#define CDC_PORT TINYUSB_CDC_ACM_0
#ifdef OFT_CABAC32
enum { REQUIRED_TESTS = 79 };
#else
enum { REQUIRED_TESTS = 78 };
#endif

typedef struct {
    unsigned count, failed, ignored, next_problem, problems;
    const char *problem[REQUIRED_TESTS];
} protocol_report_t;

static protocol_report_t boot_tests, manual_tests;
static protocol_report_t *test_report;

/* Discard pass chatter. On failure/ignore Unity flushes before resetting the
   current test flags. RUN_TEST supplies a static string for the test name. */
void __wrap_unity_putc(int c) { (void)c; }
void __wrap_unity_flush(void)
{
    if((Unity.CurrentTestFailed||Unity.CurrentTestIgnored)&&
       test_report->problems<REQUIRED_TESTS)
        test_report->problem[test_report->problems++]=Unity.CurrentTestName;
}

static bool run_protocol_tests(protocol_report_t *report)
{
    test_report=report;
    report->problems=report->next_problem=0;
    oft_protocol_run_selftests();
    report->count=Unity.NumberOfTests;
    report->failed=Unity.TestFailures;
    report->ignored=Unity.TestIgnores;
    return report->count>=REQUIRED_TESTS&&!report->failed&&!report->ignored;
}

static SemaphoreHandle_t cdc_tx_lock, boot_rx_done;
static atomic_uint cdc_tx_short, cdc_tx_dropped;
static unsigned cdc_boot_rx_dropped;
static uint8_t cdc_rx[CFG_TUD_CDC_RX_BUFSIZE];
static bool boot_rx_partial;

static size_t cdc_try_write(const void *data, size_t size, bool whole)
{
    if(xSemaphoreTake(cdc_tx_lock,0)!=pdTRUE)return 0;
    size_t sent=0;
    if(tud_cdc_n_connected(CDC_PORT)){
        if(!whole||tud_cdc_n_write_available(CDC_PORT)>=size)
            sent=tinyusb_cdcacm_write_queue(CDC_PORT,data,size);
        tud_cdc_n_write_flush(CDC_PORT); // Kick IN, never wait for the host.
    }
    xSemaphoreGive(cdc_tx_lock);
    return sent;
}

static void cdc_account_write(size_t size, size_t sent)
{
    if(sent<size){
        atomic_fetch_add_explicit(&cdc_tx_short,1,memory_order_relaxed);
        atomic_fetch_add_explicit(&cdc_tx_dropped,size-sent,memory_order_relaxed);
    }
}

static int cdc_vfs_open(const char *path, int flags, int mode)
{
    (void)path;(void)flags;(void)mode;
    return 0;
}
static int cdc_vfs_close(int fd) { (void)fd;return 0; }
static int cdc_vfs_stat(int fd, struct stat *st)
{
    (void)fd;
    memset(st,0,sizeof(*st));
    st->st_mode=S_IFCHR;
    return 0;
}
static ssize_t cdc_vfs_write(int fd, const void *data, size_t size)
{
    (void)fd;
    // One batched FIFO write (at most its available space); no TX retry in stdio.
    cdc_account_write(size,cdc_try_write(data,size,false));
    return size; // Best-effort log sink: count drops rather than make libc retry.
}

static void cdc_console_start(void)
{
    static const esp_vfs_fs_ops_t ops={
        .open=cdc_vfs_open,.close=cdc_vfs_close,.fstat=cdc_vfs_stat,.write=cdc_vfs_write,
    };
    cdc_tx_lock=xSemaphoreCreateMutex();
    boot_rx_done=xSemaphoreCreateBinary();
    ESP_ERROR_CHECK(cdc_tx_lock&&boot_rx_done?ESP_OK:ESP_ERR_NO_MEM);
    ESP_ERROR_CHECK(esp_vfs_register_fs("/dev/oftcdc",&ops,ESP_VFS_FLAG_STATIC,NULL));
    ESP_ERROR_CHECK(freopen("/dev/oftcdc","w",stdout)&&freopen("/dev/oftcdc","w",stderr)
                    ?ESP_OK:ESP_FAIL);
    ESP_ERROR_CHECK(setvbuf(stdout,NULL,_IOLBF,BUFSIZ)==0?ESP_OK:ESP_FAIL);
}

static size_t cdc_read_batch(void)
{
    return tud_cdc_n_ready(CDC_PORT)?tud_cdc_n_read(CDC_PORT,cdc_rx,sizeof(cdc_rx)):0;
}

// Only the startup task reads RX until the last pre-loop drain is complete.
static void cdc_drain_boot_rx(void)
{
    size_t size=cdc_read_batch();
    cdc_boot_rx_dropped+=size;
    if(size)boot_rx_partial=cdc_rx[size-1]!='\n';
}

static atomic_bool download_requested;
static unsigned download_stage;
static int64_t download_deadline;
static atomic_bool early_boot=true;
static void early_download_watch(void *unused)
{
    (void)unused;
    do {
        // After radio bring-up begins only app_main may request ROM download.
        if(early_boot&&download_requested){REG_SET_BIT(LP_SYSTEM_REG_SYS_CTRL_REG,LP_SYSTEM_REG_FORCE_DOWNLOAD_BOOT);esp_restart();}
        cdc_drain_boot_rx();
    } while(!ulTaskNotifyTake(pdTRUE,pdMS_TO_TICKS(10)));
    cdc_drain_boot_rx(); // Final FIFO-sized read also rearms HS bulk OUT.
    xSemaphoreGive(boot_rx_done);
    vTaskDelete(NULL);
}
static void coding_changed(int itf, cdcacm_event_t *event)
{
    (void)itf;
    /* Explicit 1200-baud touch requests ROM download; this is a volatile
       ESP32-S31 register, not an eFuse or boot-image modification. */
    if (event->line_coding_changed_data.p_line_coding->bit_rate == 1200) {
        download_requested = true;
    }
}

typedef enum { CDC_READY, BOARD_READY, UI_READY, TESTS_DONE, LOOP_READY, STAGE_COUNT } boot_stage_t;
static const char *const stage_names[STAGE_COUNT]={"cdc_ready","board_ready","ui_ready","tests_done","loop_ready"};
static boot_stage_t boot_stage;
static int64_t stage_ms[STAGE_COUNT]={-1,-1,-1,-1,-1};

static void record_stage(boot_stage_t stage)
{
    boot_stage=stage;
    stage_ms[stage]=esp_timer_get_time()/1000;
    printf("OFT_BOOT_STAGE stage=%s ms=%" PRId64 " tests=%u failures=%u ignored=%u\n",
           stage_names[stage],stage_ms[stage],boot_tests.count,boot_tests.failed,boot_tests.ignored);
    fflush(stdout);
}

static void report_test_problem(protocol_report_t *report, const char *run)
{
    if(!report->problems)return;
    unsigned i=report->next_problem;
    printf("OFT_PROTOCOL_PROBLEM run=%s case=%u/%u name=%s\n",
           run,i+1,report->problems,report->problem[i]);
    report->next_problem=(i+1)%report->problems;
}

static void serial_selftest(const char *request)
{
    oft_udp_snapshot_t udp;oft_udp_snapshot(&udp);
    oft_video_snapshot_t video;oft_video_snapshot(&video);
    const char *result;
    if(udp.state!=OFT_UDP_OFF||video.busy||heap_caps_get_free_size(MALLOC_CAP_SPIRAM)<3000000){
        puts("OFT_TEST_REFUSED disconnect camera and wait for decoder release first");
        result="refused";
    }else{
        result=run_protocol_tests(&manual_tests)?"pass":"fail";
    }
    if(request){
        // Keep the receipt on its own line even if preceding telemetry was cut.
        char reply[80];
        size_t size=snprintf(reply,sizeof(reply),"\nOFT_SELFTEST request=%s result=%s\n",request,result);
        size_t sent=0;
        for(unsigned i=0;i<4;i++){
            sent=cdc_try_write(reply,size,true);
            if(sent||i==3)break;
            vTaskDelay(1);
        }
        cdc_account_write(size,sent);
    }
}

typedef enum {
    SERIAL_CALL, SERIAL_SELFTEST, SERIAL_REFRESH, SERIAL_HEAD_MODE,
    SERIAL_GAUGE, SERIAL_SETTINGS_TEST, SERIAL_SETTINGS_MODE, SERIAL_LATENCY,
    SERIAL_TRACE_ARM, SERIAL_BENCH, SERIAL_LOSS_TEST, SERIAL_BURST,
    SERIAL_UI_HOLD, SERIAL_UI_MENU, SERIAL_HAPTIC_DOUBLE, SERIAL_PROBE,
} serial_action_t;

typedef struct {
    const char *name;
    serial_action_t action;
    union {
        void (*call)(void);
        unsigned number;
        bool enabled;
        struct { oft_gauge_action_t action; const char *label; } gauge;
    } arg;
} serial_command_t;

static const serial_command_t serial_commands[]={
    {"selftest", SERIAL_SELFTEST, {0}},
    {"preview-dump", SERIAL_CALL, {.call=oft_video_dump}},
    {"sample-dump", SERIAL_CALL, {.call=oft_video_sample_dump}},
    {"video-keyframe", SERIAL_REFRESH, {.number=0}},
    {"video-live", SERIAL_REFRESH, {.number=5000}},
    {"video-fast", SERIAL_REFRESH, {.number=3000}},
    {"video-quick", SERIAL_REFRESH, {.number=2000}},
    {"video-1500", SERIAL_REFRESH, {.number=1500}},
    {"video-1200", SERIAL_REFRESH, {.number=1200}},
    {"video-1000", SERIAL_REFRESH, {.number=1000}},
    {"video-off", SERIAL_CALL, {.call=oft_video_stop_refresh}},
    /* Page lifecycle only: no Hold gesture or nonzero motion. */
    {"video-show", SERIAL_HEAD_MODE, {.enabled=true}},
    {"video-hide", SERIAL_HEAD_MODE, {.enabled=false}},
    {"ble-scan", SERIAL_CALL, {.call=oft_ble_rescan}},
    {"gauge-audit", SERIAL_GAUGE, {.gauge={OFT_GAUGE_AUDIT,"audit"}}},
    {"gauge-access", SERIAL_GAUGE, {.gauge={OFT_GAUGE_ACCESS_RESTORE,"access_restore"}}},
    {"gauge-apply", SERIAL_GAUGE, {.gauge={OFT_GAUGE_APPLY,"apply"}}},
    {"gauge-restore", SERIAL_GAUGE, {.gauge={OFT_GAUGE_RESTORE,"restore"}}},
    {"gauge-history", SERIAL_GAUGE, {.gauge={OFT_GAUGE_HISTORY,"history"}}},
    {"gauge-model", SERIAL_GAUGE, {.gauge={OFT_GAUGE_MODEL,"model"}}},
    {"settings-refresh", SERIAL_CALL, {.call=oft_udp_settings_refresh}},
    {"settings-video-test", SERIAL_SETTINGS_TEST, {.number=0}},
    {"settings-zoom-test", SERIAL_SETTINGS_TEST, {.number=1}},
    {"settings-photo-test", SERIAL_SETTINGS_TEST, {.number=2}},
    {"settings-photo-file-test", SERIAL_SETTINGS_TEST, {.number=3}},
    {"settings-photo-size-test", SERIAL_SETTINGS_TEST, {.number=4}},
    {"settings-hd-test", SERIAL_SETTINGS_TEST, {.number=5}},
    {"settings-27k-test", SERIAL_SETTINGS_TEST, {.number=6}},
    {"settings-mode-photo", SERIAL_SETTINGS_MODE, {.number=5}},
    {"settings-mode-video", SERIAL_SETTINGS_MODE, {.number=1}},
    {"video-fresh", SERIAL_LATENCY, {.enabled=true}},
    {"video-balance", SERIAL_LATENCY, {.enabled=false}},
    {"video-trace-on", SERIAL_TRACE_ARM, {0}},
    {"video-trace", SERIAL_CALL, {.call=oft_video_trace_dump}},
    {"video-bench", SERIAL_BENCH, {0}},
    {"video-loss-test", SERIAL_LOSS_TEST, {0}},
    {"video-burst", SERIAL_BURST, {.number=3}},
    {"video-burst6", SERIAL_BURST, {.number=6}},
    {"video-idr", SERIAL_CALL, {.call=oft_video_idr_only}},
    {"ui-hold-test", SERIAL_UI_HOLD, {0}},
    {"ui-menu-test", SERIAL_UI_MENU, {0}},
    {"haptic-double-test", SERIAL_HAPTIC_DOUBLE, {0}},
    {"haptic-test", SERIAL_CALL, {.call=oft_motion_haptic_test}},
    {"probe-yaw+", SERIAL_PROBE, {.number=0}},
    {"probe-yaw-", SERIAL_PROBE, {.number=1}},
    {"probe-pitch+", SERIAL_PROBE, {.number=2}},
    {"probe-pitch-", SERIAL_PROBE, {.number=3}},
};

static void serial_dispatch(char *line)
{
    /* A marker is timestamp-only; its text cannot encode an action. */
    if(strncmp(line,"mark-",5)==0){
        const char *name=line+5;
        if(*name&&strspn(name,"0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ")==strlen(name))
            printf("OFT_MARK us=%lld name=%s\n",(long long)esp_timer_get_time(),name);
        return;
    }
    char *request=strchr(line,' ');
    if(request)*request++='\0';
    for(size_t i=0;i<sizeof(serial_commands)/sizeof(serial_commands[0]);i++){
        const serial_command_t *cmd=&serial_commands[i];
        if(strcmp(line,cmd->name)!=0)continue;
        /* Only selftest takes an argument, and only an opaque host token. */
        if(request&&(cmd->action!=SERIAL_SELFTEST||strlen(request)!=16||
            strspn(request,"0123456789abcdef")!=16))return;
        switch(cmd->action){
        case SERIAL_CALL:cmd->arg.call();break;
        case SERIAL_SELFTEST:serial_selftest(request);break;
        case SERIAL_REFRESH:{
            unsigned interval=cmd->arg.number;
            bool accepted=oft_video_refresh(interval);
            if(interval)printf("OFT_VIDEO_REQUEST accepted=%d interval_ms=%u\n",accepted,interval);
            else printf("OFT_VIDEO_REQUEST accepted=%d\n",accepted);
            break;
        }
        case SERIAL_HEAD_MODE:oft_udp_head_mode(cmd->arg.enabled);break;
        case SERIAL_GAUGE:
            printf("OFT_GAUGE request=%s accepted=%d\n",cmd->arg.gauge.label,oft_gauge_request(cmd->arg.gauge.action));break;
        case SERIAL_SETTINGS_TEST:printf("OFT_SETTINGS_TEST accepted=%d\n",oft_udp_settings_test(cmd->arg.number));break;
        case SERIAL_SETTINGS_MODE:printf("OFT_SETTINGS_MODE accepted=%d\n",oft_udp_setting(OFT_SET_MODE,cmd->arg.number,0));break;
        case SERIAL_LATENCY:oft_video_latency_mode(cmd->arg.enabled);break;
        case SERIAL_TRACE_ARM:printf("OFT_VIDEO_TRACE armed=%d\n",oft_video_trace_arm());break;
        case SERIAL_BENCH:printf("OFT_BENCH_REQUEST accepted=%d\n",oft_video_benchmark());break;
        case SERIAL_LOSS_TEST:printf("OFT_VIDEO_LOSS_TEST accepted=%d\n",oft_video_loss_test());break;
        case SERIAL_BURST:
            printf("OFT_VIDEO_BURST accepted=%d maximum=%u seconds=120\n",oft_video_burst_trial(cmd->arg.number),cmd->arg.number);break;
        case SERIAL_UI_HOLD:printf("OFT_UI_HOLD_REQUEST accepted=%d\n",oft_ui_hold_test());break;
        case SERIAL_UI_MENU:printf("OFT_UI_MENU_REQUEST accepted=%d\n",oft_ui_menu_test());break;
        case SERIAL_HAPTIC_DOUBLE:
            oft_motion_head_ack(true);puts("OFT_HAPTIC_DOUBLE started=1 camera_input=0");break;
        case SERIAL_PROBE:printf("OFT_PROBE request=%u accepted=%d\n",cmd->arg.number,oft_udp_probe(cmd->arg.number));break;
        }
        return;
    }
}

static void *stack_base(const char *name)
{
    TaskHandle_t task=xTaskGetHandle(name);
    return task?xTaskGetStackStart(task):NULL;
}

/* Tests gate radio startup; live control also requires profile, session,
   heartbeat, priming-center receipt and a fresh physical touch gesture. */
void app_main(void)
{
    const tinyusb_config_t usb = TINYUSB_DEFAULT_CONFIG();
    ESP_ERROR_CHECK(tinyusb_driver_install(&usb));
    const tinyusb_config_cdcacm_t cdc = {.callback_line_coding_changed = coding_changed};
    ESP_ERROR_CHECK(tinyusb_cdcacm_init(&cdc));
    cdc_console_start();
    TaskHandle_t early_watch;
    if(xTaskCreatePinnedToCore(early_download_watch,"oft_early_usb",2048,NULL,6,&early_watch,0)!=pdPASS)ESP_ERROR_CHECK(ESP_ERR_NO_MEM);
    record_stage(CDC_READY);
    vTaskDelay(pdMS_TO_TICKS(3000)); // Enumerate CDC before display/tests; explicit1200-baud recovery stays available.
    esp_err_t board_result=oft_board_display_start();
    if(board_result==ESP_OK){
        // The board call creates the LVGL UI before it returns; flushes are tracked separately.
        record_stage(BOARD_READY);
        record_stage(UI_READY);
    }else{
        printf("OFT_BOARD init=%s\n",esp_err_to_name(board_result));
    }
    esp_chip_info_t chip;
    esp_chip_info(&chip);
    bool tests_passed=run_protocol_tests(&boot_tests);
    record_stage(TESTS_DONE);
    bool ble_started=false;
    esp_err_t radio_result=ESP_ERR_INVALID_STATE;
    early_boot=false;
    if(board_result==ESP_OK&&tests_passed){
        esp_err_t motion_result=oft_motion_start();
        printf("OFT_MOTION start=%s\n",esp_err_to_name(motion_result));
        printf("OFT_PERIPHERALS start=%s\n",esp_err_to_name(oft_peripherals_start()));
        radio_result=oft_network_start();
        if(radio_result==ESP_OK){
            radio_result=oft_ble_start();
            ble_started=radio_result==ESP_OK;
        }
        if(radio_result==ESP_OK)radio_result=oft_udp_start();
        if(radio_result==ESP_OK)oft_video_start();
    }
    xTaskNotifyGive(early_watch);
    ESP_ERROR_CHECK(xSemaphoreTake(boot_rx_done,pdMS_TO_TICKS(100))==pdTRUE?ESP_OK:ESP_ERR_TIMEOUT);
    static char command[64];size_t command_size=0;
    // Never interpret the continuation of a line drained before readiness.
    bool discard_command=boot_rx_partial;
    record_stage(LOOP_READY);
    /* These workers persist after successful startup. Record actual allocation
       bases once; do not scan FreeRTOS task lists in the periodic status loop. */
    void *main_stack=xTaskGetStackStart(NULL);
    void *lvgl_stack=board_result==ESP_OK?stack_base("taskLVGL"):NULL;
    void *touch_stack=board_result==ESP_OK?stack_base("oft_touch"):NULL;
    void *motion_stack=stack_base("oft_motion");
    void *udp_stack=stack_base("oft_udp");
    int64_t next_status=0;
    while (true) {
        if (download_requested) {
            oft_motion_haptic(false);
            if(!download_stage){oft_udp_stop();download_stage=1;download_deadline=esp_timer_get_time()+5000000;}
            oft_udp_snapshot_t u;oft_udp_snapshot(&u);
            if(download_stage==1&&(u.state==OFT_UDP_OFF||u.state==OFT_UDP_FAULT)){
                oft_network_stop_status(true);
                if(ble_started)oft_ble_disconnect(); /* BLE queues the Wi-Fi stop. */
                else oft_network_stop();
                download_stage=2;
                puts("OFT_DOWNLOAD waiting for radio shutdown");
            }
            oft_ble_snapshot_t b;oft_ble_snapshot(&b);
            esp_err_t stop_rc=oft_network_stop_status(false);
            if(esp_timer_get_time()>=download_deadline){
                printf("OFT_DOWNLOAD cancelled: shutdown unconfirmed, stage=%u wifi_rc=0x%x\n",download_stage,(unsigned)stop_rc);
                download_requested=false;download_stage=0;
            }else if(download_stage==2&&stop_rc!=ESP_ERR_NOT_FINISHED&&
                (!ble_started||b.state==OFT_BLE_IDLE||b.state==OFT_BLE_OFF||b.state==OFT_BLE_FAULT)){
                if(stop_rc==ESP_OK){
                    puts("OFT_DOWNLOAD radio shutdown confirmed, wifi_rc=0x0");
                    REG_SET_BIT(LP_SYSTEM_REG_SYS_CTRL_REG, LP_SYSTEM_REG_FORCE_DOWNLOAD_BOOT);
                    esp_restart();
                }
                printf("OFT_DOWNLOAD cancelled: Wi-Fi shutdown failed, rc=0x%x (%s)\n",(unsigned)stop_rc,esp_err_to_name(stop_rc));
                download_requested=false;download_stage=0;
            }
        }
        size_t received=cdc_read_batch();
        for(size_t i=0;i<received;i++){
            char c=(char)cdc_rx[i];
            if(c=='\n'){
                if(!discard_command){
                    if(command_size&&command[command_size-1]=='\r')command_size--;
                    command[command_size]='\0';
                    serial_dispatch(command);
                }
                command_size=0;discard_command=false;
            }else if(!discard_command&&c!='\0'&&command_size<sizeof(command)-1)command[command_size++]=c;
            else discard_command=true;
        }
        if(esp_timer_get_time()<next_status){
            vTaskDelay(2);
            continue;
        }
        printf("\nOFT_BOOT stage=%s cdc_ready_ms=%" PRId64 " board_ready_ms=%" PRId64
               " tests_done_ms=%" PRId64 " ui_ready_ms=%" PRId64 " loop_ready_ms=%" PRId64
               " boot_tests=%u boot_failures=%u boot_ignored=%u tx_short=%u tx_drop_bytes=%u boot_rx_drop_bytes=%u"
               " board_error=%s target=esp32s31 cores=%u revision=%u uptime_ms=%" PRId64 " heap=%u min_heap=%u\n",
               stage_names[boot_stage],stage_ms[CDC_READY],stage_ms[BOARD_READY],stage_ms[TESTS_DONE],
               stage_ms[UI_READY],stage_ms[LOOP_READY],boot_tests.count,boot_tests.failed,boot_tests.ignored,
               atomic_load(&cdc_tx_short),atomic_load(&cdc_tx_dropped),cdc_boot_rx_dropped,
               esp_err_to_name(board_result),chip.cores,chip.revision,esp_timer_get_time()/1000,
               (unsigned)esp_get_free_heap_size(),(unsigned)esp_get_minimum_free_heap_size());
        const protocol_report_t *latest=manual_tests.count?&manual_tests:&boot_tests;
        printf("OFT_PROTOCOL tests=%u failures=%u ignored=%u\n",latest->count,latest->failed,latest->ignored);
        report_test_problem(&boot_tests,"boot");
        report_test_problem(&manual_tests,"manual");
        static oft_video_snapshot_t preview;oft_video_snapshot(&preview);
        static oft_udp_snapshot_t video_udp;oft_udp_snapshot(&video_udp);
        multi_heap_info_t hp_dma;
        heap_caps_get_info(&hp_dma,MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT|MALLOC_CAP_DMA);
        printf("OFT_MEMORY psram_mhz=%d cpu_mhz=%d stack_base_main=%p lvgl=%p touch=%p motion=%p udp=%p hp_dma_free=%u hp_dma_largest=%u\n",
               CONFIG_SPIRAM_SPEED,CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ,main_stack,lvgl_stack,touch_stack,motion_stack,udp_stack,
               (unsigned)hp_dma.total_free_bytes,(unsigned)hp_dma.largest_free_block);
        static oft_peripherals_snapshot_t peripheral;oft_peripherals_snapshot(&peripheral);
        printf("OFT_LOCAL_BATTERY valid=%d percent=%u mv=%u ma=%d design_mah=%u errors=%u presses=%u queued=%u\n",peripheral.battery_valid,peripheral.percent,peripheral.millivolts,peripheral.milliamps,peripheral.design_mah,peripheral.read_errors,peripheral.button_presses,peripheral.button_queued);
        printf("OFT_GAUGE_ESTIMATE configured=%d calibrated=0\n",peripheral.gauge_configured);
        static oft_settings_snapshot_t setting;oft_udp_settings_snapshot(&setting);
        printf("OFT_SETTINGS busy=%d sent=%u confirmed=%u errors=%u video=%d res=%02x fps=%u pairs=%u lens_valid=%d lens=%u photo=%d size=%u aspect=%u file=%u size_caps=%u file_caps=%u detail=%s\n",setting.busy,setting.sent,setting.confirmed,setting.errors,setting.values.video_valid,setting.values.resolution,setting.values.fps,setting.values.pair_count,setting.values.lens_valid,setting.values.lens,setting.values.photo_valid,setting.values.photo_size,setting.values.photo_aspect,setting.values.photo_file,setting.values.photo_size_count,setting.values.photo_file_count,setting.detail);
        printf("OFT_CAMERA mode=%u valid=%d recording=%d flags=%08lx age_ms=%lld shutter_sent=%u errors=%u busy=%d detail=%s\n",video_udp.camera.raw_mode,video_udp.camera.valid,video_udp.camera.recording,(unsigned long)video_udp.camera.flags,(long long)((esp_timer_get_time()-video_udp.camera.updated_us)/1000),video_udp.shutter_sent,video_udp.shutter_errors,video_udp.shutter_busy,video_udp.shutter_detail);
        printf("OFT_VIDEO_POLICY fresh=%d budget_ms=%u interval_ms=%u\n",preview.low_latency,preview.latency_budget_ms,preview.refresh_interval_ms);
        printf("OFT_VIDEO_BURST budget=%u p_decoded=%u last_idr=%lu\n",preview.burst_frames,preview.decoded_predicted_frames,(unsigned long)preview.last_idr_generation);
        printf("OFT_VIDEO_LATENCY output_age_ms=%u deadline_drops=%u\n",preview.output_age_ms,preview.deadline_drops);
        printf("OFT_CONVERT_TEST reference_us=%u mapped_us=%u\n",preview.convert_reference_us,preview.convert_mapped_us);
        printf("OFT_VIDEO_ADAPT selected_p=%u idr_ms=%u p_ms=%u\n",preview.selected_p_frames,preview.last_idr_decode_ms,preview.p_decode_ms);
        printf("OFT_VIDEO_OUTPUT direct=%u drained=%u timestamp_mismatch=%u\n",preview.direct_outputs,preview.drained_outputs,preview.timestamp_mismatches);
        printf("OFT_VIDEO_RECOVERY active=%d retry_after_ms=%u count=%u\n",preview.refresh_recovering,preview.retry_after_ms,preview.refresh_recoveries);
        printf("OFT_VIDEO_REFRESH requests=%u replies=%u failures=%u completed=%u auto=%d pending=%d\n",
            video_udp.keyframe_requests,video_udp.keyframe_replies,video_udp.keyframe_failures,
            preview.refresh_completed,preview.sparse_live,video_udp.keyframe_pending);
        printf("OFT_VIDEO_CODEC slice=%u ref=%u intra=%u idr=%u nonref=%u stack_free=%u internal_free=%u source_age_ms=%u\n",preview.slice_type,preview.nal_reference,preview.intra_units,preview.idr_units,preview.nonreference_units,preview.stack_free,(unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),preview.source_age_ms);
        printf("OFT_VIDEO decoded=%u presented=%u errors=%u au_drops=%u pending=%u bytes=%u age_ms=%u decode_ms=%u convert_ms=%u fps_milli=%u\n",
            preview.decoded_frames,preview.presented_frames,preview.decode_errors,preview.au_queue_drops,
            preview.queued_units,preview.queued_bytes,preview.queue_age_ms,preview.decode_ms,preview.convert_ms,preview.fps_milli);
        if(preview.codec_error[0])printf("OFT_PREVIEW_CODEC input_bytes=%u copy_errors=%u error=%s\n",preview.decode_input_bytes,preview.copy_errors,preview.codec_error);
        printf("OFT_PREVIEW ready=%d busy=%d packets=%u queue_drops=%u units=%u assembly_drops=%u invalid=%u attempts=%u mask=%08lx au_bytes=%u result=%d size=%ux%u decode_ms=%u psram_free=%u detail=%s\n",
            preview.ready,preview.busy,preview.packets,preview.queue_drops,preview.units,preview.assembly_drops,preview.invalid,preview.attempts,
            (unsigned long)preview.nal_mask,(unsigned)preview.au_bytes,preview.decoder_result,preview.width,preview.height,preview.decode_ms,
            (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM),preview.detail);
        oft_display_stats_t display=oft_board_display_stats();
        oft_touch_stats_t touch_stats;oft_touch_stats(&touch_stats);
        printf("OFT_INPUT_TIMING poll_max_us=%u errors=%u render_max_us=%u render_last_us=%u head_press=%u head_release=%u\n",(unsigned)touch_stats.max_gap_us,(unsigned)touch_stats.errors,(unsigned)display.render_max_us,(unsigned)display.render_last_us,(unsigned)touch_stats.head_presses,(unsigned)touch_stats.head_releases);
        printf("OFT_DISPLAY alignment_test=%d flushes=%" PRIu32 " unaligned=%" PRIu32 "\n",
               display.alignment_selftest_passed,display.flushes,display.unaligned_flushes);
        static oft_ble_snapshot_t ble;oft_ble_snapshot(&ble);
        printf("OFT_BLE init=%s state=%u choices=%u mtu=%u notifications=%u frames=%u writes=%u errors=%u disconnects=%u battery=%d\n",
            esp_err_to_name(radio_result),ble.state,ble.choice_count,ble.mtu,ble.notifications,ble.frames,
            ble.writes,ble.errors,ble.disconnects,ble.battery_valid?ble.battery:-1);
        printf("OFT_SCAN advertisements=%u dji=%u fff0=%u\n",ble.advertisements,ble.dji_advertisements,ble.fff0_advertisements);
        printf("OFT_BLE_REPLY matched=%u flags=%02x pairing_status=%u\n",ble.matched_replies,ble.last_reply_flags,ble.pairing_status);
        static oft_network_snapshot_t wifi;oft_network_snapshot(&wifi);
        printf("OFT_WIFI state=%u attempts=%u reason=%d\n",wifi.state,wifi.attempts,wifi.last_reason);
        static oft_udp_snapshot_t udp;oft_udp_snapshot(&udp);
        printf("OFT_UDP_DETAIL %s\n",udp.detail);
        if(udp.state==OFT_UDP_FAULT)puts("OFT_UDP_STATUS state=fault");
        printf("OFT_UDP state=%u port=%u packets=%u media=%u ack=%u max_ack_gap_us=%u registration=%u enable=%u heartbeat=%u/%u invalid=%u ambiguous=%u stack_free=%u\n",
            udp.state,udp.local_port,udp.packets,udp.media_packets,udp.acks,(unsigned)udp.max_ack_gap_us,udp.registrations,
            udp.enable_count,udp.heartbeat_replies,udp.heartbeat_sent,udp.invalid_packets,udp.ambiguous_status,(unsigned)udp.stack_free);
        printf("OFT_UDP_CONTROL nonzero=%u zero=%u failures=%u probe_done=%d raw_candidates=%d,%d,%d\n",
            udp.nonzero_commands,udp.zero_commands,udp.control_failures,udp.probe_done,udp.gimbal_raw[0],udp.gimbal_raw[1],udp.gimbal_raw[2]);
        if(udp.gimbal_updated_us){
            /* Bounded 1Hz raw snapshot outside the network callback. Preserve
               unknown fields, not just the currently selected candidates. */
            char hex[125];for(unsigned i=0;i<62;i++)snprintf(hex+i*2,3,"%02x",udp.gimbal_frame[i]);
            printf("OFT_GIMBAL_SNAPSHOT us=%lld duml=%s\n",(long long)udp.gimbal_updated_us,hex);
        }
        for(unsigned s=0;s<2;s++)if(udp.gimbal_status_size[s]){
            char hex[193];for(unsigned i=0;i<udp.gimbal_status_size[s];i++)snprintf(hex+i*2,3,"%02x",udp.gimbal_status_frame[s][i]);
            printf("OFT_GIMBAL_STATUS us=%lld duml=%s\n",(long long)udp.gimbal_status_us[s],hex);
        }
        printf("OFT_UDP_STOP receipt=%d first_zero_delay_us=%u\n",udp.zero_receipt_confirmed,(unsigned)udp.first_zero_delay_us);
        printf("OFT_INPUT live=%d state=%u mock_commands=%u mock_zeros=%u actions=%u\n",udp.live_enabled,udp.control_state,udp.mock_commands,udp.mock_zeros,udp.action_count);
        printf("OFT_HEAD mode=%d held=%d sensor_ready=%d relative_deg=%.3f,%.3f tracking=%d trial_clamped=%d camera_deg=%.3f,%.3f target_deg=%.3f,%.3f physical_gain_validated=0\n",udp.head_mode,udp.head_held,udp.head_sensor_ready,(double)udp.head_yaw_deg,(double)udp.head_pitch_deg,
            udp.head_tracking,udp.head_trial_guard,(double)udp.head_camera_yaw,(double)udp.head_camera_pitch,(double)udp.head_target_yaw,(double)udp.head_target_pitch);
        printf("OFT_HEAD_LIMIT mask=%u source=bench_soft_envelope\n",udp.head_limit_mask);
        printf("OFT_HEAD_DIRECTION yaw_held=%d\n",udp.head_yaw_held);
        printf("OFT_YAW_ALIGNMENT valid=%d shift_deg=%.3f\n",udp.head_yaw_aligned,(double)udp.head_yaw_shift);
        oft_rx_queue_stats_t rxq=oft_rx_queue_stats();
        printf("OFT_RXQ posts=%u drops=%u high_water=%u capacity=%u\n",rxq.posts,rxq.drops,rxq.high_water,rxq.capacity);
        static oft_motion_snapshot_t motion;oft_motion_snapshot(&motion);
        printf("OFT_IMU_INIT stage=%u result=%s\n",motion.imu_init_stage,esp_err_to_name(motion.imu_init_error));
        printf("OFT_IMU_RECOVERY ready=%d epoch=%u recoveries=%u bias_ready=%d event_drops=%u\n",motion.orientation_ready,motion.orientation_epoch,motion.recovery_count,motion.bias_ready,motion.event_drops);
        /* USB logging must not block the100Hz sensor/haptic task. These events
           keep their original MCU timestamps; overflow drops logs, not samples. */
        oft_motion_event_t event;
        for(unsigned i=0;i<32&&oft_motion_event_pop(&event);i++){
            if(event.gap)printf("orientation_gap us=%lld dt_us=%lld epoch=%u bias_retained=1\n",(long long)event.timestamp_us,(long long)event.interval_us,event.epoch);
            else printf("haptic_edge us=%lld on=%d\n",(long long)event.timestamp_us,event.on);
        }
        printf("OFT_IMU ok=%d id=%02x calibrated=%d samples=%u errors=%u a=%.4f,%.4f,%.4f g=%.4f,%.4f,%.4f q=%.5f,%.5f,%.5f,%.5f\n",
            motion.imu_ok,motion.imu_id,motion.bias_ready,motion.samples,motion.errors,
            (double)motion.accel[0],(double)motion.accel[1],(double)motion.accel[2],(double)motion.gyro[0],(double)motion.gyro[1],(double)motion.gyro[2],
            (double)motion.orientation.w,(double)motion.orientation.x,(double)motion.orientation.y,(double)motion.orientation.z);
        printf("OFT_MAG ok=%d,%d id=%02x,%02x uT=%.2f,%.2f,%.2f / %.2f,%.2f,%.2f motor=%d\n",
            motion.mag_ok[0],motion.mag_ok[1],motion.mag_id[0],motion.mag_id[1],
            (double)motion.mag_ut[0][0],(double)motion.mag_ut[0][1],(double)motion.mag_ut[0][2],
            (double)motion.mag_ut[1][0],(double)motion.mag_ut[1][1],(double)motion.mag_ut[1][2],motion.motor_on);
        printf("OFT_MAG_RAW valid=%u,%u raw=%d,%d,%d / %d,%d,%d rhall=%u,%u age_ms=%lld,%lld\n",
            motion.mag_valid_axes[0],motion.mag_valid_axes[1],
            motion.mag_raw[0][0],motion.mag_raw[0][1],motion.mag_raw[0][2],
            motion.mag_raw[1][0],motion.mag_raw[1][1],motion.mag_raw[1][2],
            motion.mag_rhall[0],motion.mag_rhall[1],
            (long long)((esp_timer_get_time()-motion.mag_sample_us[0])/1000),
            (long long)((esp_timer_get_time()-motion.mag_sample_us[1])/1000));
        fflush(stdout);
        next_status=esp_timer_get_time()+1000000;
        vTaskDelay(2);
    }
}
