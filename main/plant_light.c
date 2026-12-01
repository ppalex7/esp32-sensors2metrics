#include "plant_light.h"

#include <stdatomic.h>
#include <stdlib.h>
#include <time.h>

#include "driver/gpio.h"
#include "driver/ledc.h"
#include "esp_log.h"
#include "esp_netif_sntp.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "nvs.h"
#include "sdkconfig.h"

#define LIGHT_GPIO GPIO_NUM_14
#define LIGHT_PWM_MODE LEDC_LOW_SPEED_MODE
#define LIGHT_PWM_TIMER LEDC_TIMER_0
#define LIGHT_PWM_CHANNEL LEDC_CHANNEL_0
enum {
    LIGHT_PWM_FREQ_HZ = 5000,
    LIGHT_PWM_BITS = 13,
    LIGHT_PWM_MAX_DUTY = 1U << LIGHT_PWM_BITS,
    LIGHT_FADE_MS = 8000,
    LIGHT_FADE_STEP = 16,
    LIGHT_FADE_STEPS = LIGHT_PWM_MAX_DUTY / LIGHT_FADE_STEP,
    // 512 steps, 78 PWM cycles per step: a full ramp takes about 7.99 s.
    LIGHT_FADE_CYCLES_PER_STEP = (LIGHT_PWM_FREQ_HZ * LIGHT_FADE_MS + 500 * LIGHT_FADE_STEPS) /
                                 (1000 * LIGHT_FADE_STEPS),
};
_Static_assert(CONFIG_DEBUG_PIN != LIGHT_GPIO, "Plant lighting GPIO conflicts with DEBUG_PIN");
_Static_assert(CONFIG_I2C_MASTER_SDA != LIGHT_GPIO && CONFIG_I2C_MASTER_SCL != LIGHT_GPIO,
               "Plant lighting GPIO conflicts with I2C");

static const char *TAG = "plant_light";
static const char *NAMESPACE = "plant_light";
static const char *KEY = "settings";
enum { SETTINGS_VERSION = 1 };

// Persist the schedule and mode together. Manual output is intentionally volatile.
typedef struct {
    uint16_t on_minute;
    uint16_t off_minute;
    uint8_t automatic;
    uint8_t version;
} StoredSettings;

static PlantLightSettings saved_settings = { .on_minute = 8 * 60, .off_minute = 20 * 60, .automatic = false };
static bool active_automatic;
static SemaphoreHandle_t lock;
static atomic_bool synchronized = false;
static bool manual_on;
static bool output_on; // Target state; the measured hardware duty may still be ramping.

esp_err_t plant_light_gpio_init(void)
{
    // Set the output latch low before enabling the driver, so there is no software startup pulse.
    // The external gate-to-source resistor holds the MOSFET off before the firmware runs.
    esp_err_t err = gpio_set_level(LIGHT_GPIO, 0);
    if (err != ESP_OK) {
        return err;
    }
    gpio_config_t config = {
        .pin_bit_mask = 1ULL << LIGHT_GPIO,
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_ENABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    err = gpio_config(&config);
    if (err != ESP_OK) {
        return err;
    }

    // Keep GPIO low while setting up the timer and connect the PWM channel at zero duty.
    ledc_timer_config_t timer = {
        .speed_mode = LIGHT_PWM_MODE,
        .timer_num = LIGHT_PWM_TIMER,
        .duty_resolution = LEDC_TIMER_13_BIT,
        .freq_hz = LIGHT_PWM_FREQ_HZ,
        .clk_cfg = LEDC_USE_PLL_DIV_CLK,
    };
    err = ledc_timer_config(&timer);
    if (err != ESP_OK) {
        return err;
    }
    ledc_channel_config_t channel = {
        .gpio_num = LIGHT_GPIO,
        .speed_mode = LIGHT_PWM_MODE,
        .channel = LIGHT_PWM_CHANNEL,
        .intr_type = LEDC_INTR_DISABLE,
        .timer_sel = LIGHT_PWM_TIMER,
        .duty = 0,
        .hpoint = 0,
    };
    err = ledc_channel_config(&channel);
    if (err != ESP_OK) {
        return err;
    }
    return ledc_fade_func_install(0);
}

static esp_err_t load_settings(void)
{
    nvs_handle_t handle;
    esp_err_t err = nvs_open(NAMESPACE, NVS_READONLY, &handle);
    if (err != ESP_OK) {
        return err == ESP_ERR_NVS_NOT_FOUND ? ESP_OK : err;
    }
    StoredSettings stored = {0};
    size_t size = sizeof(stored);
    err = nvs_get_blob(handle, KEY, &stored, &size);
    nvs_close(handle);
    if (err != ESP_OK) {
        return err == ESP_ERR_NVS_NOT_FOUND ? ESP_OK : err;
    }
    PlantLightSettings loaded = {
        .on_minute = stored.on_minute,
        .off_minute = stored.off_minute,
        .automatic = stored.automatic != 0,
    };
    if (size != sizeof(stored) || stored.version != SETTINGS_VERSION || stored.automatic > 1 ||
        !plant_light_settings_valid(&loaded)) {
        return ESP_ERR_INVALID_STATE;
    }
    saved_settings = loaded;
    return ESP_OK;
}

static bool get_local_time(struct tm *local)
{
    if (!atomic_load(&synchronized)) {
        return false;
    }
    time_t now = time(NULL);
    return localtime_r(&now, local) != NULL;
}

// All state and output changes are serialized between the HTTP task and the scheduler.
static PlantLightSettings active_settings_locked(void)
{
    PlantLightSettings active = saved_settings;
    active.automatic = active_automatic;
    return active;
}

static void set_mode_locked(bool automatic)
{
    if (active_automatic != automatic) {
        manual_on = false;
        active_automatic = automatic;
    }
}

static void update_output_locked(void)
{
    struct tm local = {0};
    bool ready = get_local_time(&local);
    PlantLightSettings active = active_settings_locked();
    bool desired = plant_light_should_be_on(&active, ready, local.tm_hour * 60 + local.tm_min, manual_on);
    if (desired != output_on) {
        // Cancel any in-flight fade and ramp from the current hardware duty. The fixed
        // slope makes a complete transition ~8 s and a partial reversal proportionally shorter.
        ESP_ERROR_CHECK(ledc_fade_stop(LIGHT_PWM_MODE, LIGHT_PWM_CHANNEL));
        ESP_ERROR_CHECK(ledc_set_fade_step_and_start(LIGHT_PWM_MODE, LIGHT_PWM_CHANNEL,
                                                    desired ? LIGHT_PWM_MAX_DUTY : 0,
                                                    LIGHT_FADE_STEP, LIGHT_FADE_CYCLES_PER_STEP,
                                                    LEDC_FADE_NO_WAIT));
        output_on = desired;
        ESP_LOGI(TAG, "Lighting fade %s", output_on ? "on" : "off");
    }
}

static void lighting_task(void *arg)
{
    (void)arg;
    while (true) {
        xSemaphoreTake(lock, portMAX_DELAY);
        update_output_locked();
        xSemaphoreGive(lock);
        vTaskDelay(pdMS_TO_TICKS(5000));
    }
}

esp_err_t plant_light_init(void)
{
    if (setenv("TZ", CONFIG_PLANT_LIGHTING_TIMEZONE, 1) != 0) {
        return ESP_FAIL;
    }
    tzset();
    esp_err_t err = load_settings();
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Cannot load lighting settings (%s); using manual/off defaults", esp_err_to_name(err));
    }
    active_automatic = saved_settings.automatic;
    lock = xSemaphoreCreateMutex();
    if (!lock) {
        return ESP_ERR_NO_MEM;
    }
    if (xTaskCreate(lighting_task, "plant_light", 3072, NULL, 4, NULL) != pdPASS) {
        vSemaphoreDelete(lock);
        lock = NULL;
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

static void time_synchronized(struct timeval *tv)
{
    (void)tv;
    // Called by SNTP after setting system time. No blocking work in the network task.
    atomic_store(&synchronized, true);
}

esp_err_t plant_light_start_sntp(void)
{
    esp_sntp_config_t config = ESP_NETIF_SNTP_DEFAULT_CONFIG(CONFIG_PLANT_LIGHTING_NTP_SERVER);
    config.sync_cb = time_synchronized;
    config.wait_for_sync = false;
    // ESP-IDF periodically resynchronizes (CONFIG_LWIP_SNTP_UPDATE_DELAY, normally one hour).
    return esp_netif_sntp_init(&config);
}

PlantLightStatus plant_light_get_status(void)
{
    xSemaphoreTake(lock, portMAX_DELAY);
    PlantLightStatus status = {
        .settings = active_settings_locked(),
        .saved_automatic = saved_settings.automatic,
        .output_on = output_on,
    };
    uint32_t duty = ledc_get_duty(LIGHT_PWM_MODE, LIGHT_PWM_CHANNEL);
    status.brightness_percent = (duty * 100 + LIGHT_PWM_MAX_DUTY / 2) / LIGHT_PWM_MAX_DUTY;
    status.fading = duty != (output_on ? LIGHT_PWM_MAX_DUTY : 0);
    struct tm local;
    status.clock_ready = get_local_time(&local);
    if (status.clock_ready) {
        strftime(status.local_time, sizeof(status.local_time), "%H:%M:%S %z", &local);
    }
    xSemaphoreGive(lock);
    return status;
}

esp_err_t plant_light_save(const PlantLightSettings *updated)
{
    if (!plant_light_settings_valid(updated)) {
        return ESP_ERR_INVALID_ARG;
    }
    StoredSettings stored = {
        .on_minute = updated->on_minute,
        .off_minute = updated->off_minute,
        .automatic = updated->automatic,
        .version = SETTINGS_VERSION,
    };
    // The HTTP task is the only settings writer. Publish only after a successful commit.
    nvs_handle_t handle;
    esp_err_t err = nvs_open(NAMESPACE, NVS_READWRITE, &handle);
    if (err != ESP_OK) {
        return err;
    }
    err = nvs_set_blob(handle, KEY, &stored, sizeof(stored));
    if (err == ESP_OK) {
        err = nvs_commit(handle);
    }
    nvs_close(handle);
    if (err == ESP_OK) {
        xSemaphoreTake(lock, portMAX_DELAY);
        saved_settings = *updated;
        set_mode_locked(updated->automatic);
        update_output_locked();
        xSemaphoreGive(lock);
    }
    return err;
}

void plant_light_set_mode(bool automatic)
{
    xSemaphoreTake(lock, portMAX_DELAY);
    set_mode_locked(automatic);
    update_output_locked();
    xSemaphoreGive(lock);
}

esp_err_t plant_light_set_manual(bool on)
{
    xSemaphoreTake(lock, portMAX_DELAY);
    struct tm local;
    if (active_automatic || (on && !get_local_time(&local))) {
        xSemaphoreGive(lock);
        return ESP_ERR_INVALID_STATE;
    }
    manual_on = on;
    update_output_locked();
    xSemaphoreGive(lock);
    return ESP_OK;
}
