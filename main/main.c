#include <stdio.h>
#include <string.h>

#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_rom_sys.h"
#include "esp_sleep.h"
#include "esp_timer.h"
#include "sdkconfig.h"

#include "bme280.h"
#include "bmx_hal.h"
#include "cJSON.h"
#include "ds18b20.h"
#include "onewire_bus.h"
#include "scd4x_i2c.h"

#include "wifi.h"
#include "metrics.h"

#define SLEEP_TIME_SEC 300

RTC_DATA_ATTR uint64_t rtc_total_uptime_us = 0;

static gpio_num_t i2c_gpio_sda = CONFIG_I2C_MASTER_SDA;
static gpio_num_t i2c_gpio_scl = CONFIG_I2C_MASTER_SCL;
static i2c_port_t i2c_port = I2C_NUM_0;
static i2c_master_bus_handle_t i2c_bus;
static i2c_master_dev_handle_t bme_handle;
static struct bme280_dev bmx_sensor;
static struct bme280_data bme_data;
static bool bme_rdy;

static const char *TAG = "Greenhouse";

static volatile int b_tmp_metric = false;

static onewire_bus_handle_t onewire_bus = NULL;
static ds18b20_device_handle_t ds18b20_handle;
static float soil_temperature = 0;
static bool soil_rdy;

static float voltage = 0;
static bool voltage_rdy;

void light_sleep(uint32_t period_us, void *intf_ptr)
{
    esp_sleep_enable_timer_wakeup(period_us);
    esp_light_sleep_start();
    // esp_rom_delay_us(period_us);
}

void configure_1wire()
{
    onewire_bus_config_t bus_config = {
        .bus_gpio_num = GPIO_NUM_1,
    };
    onewire_bus_rmt_config_t rmt_config = {
        .max_rx_bytes = 10};

    // Создаем шину
    onewire_new_bus_rmt(&bus_config, &rmt_config, &onewire_bus);

    ds18b20_config_t my_cfg = {};
    onewire_device_t my_device = {
        .bus = onewire_bus,
        .address = 0xBE0224E95847F828ULL};

    ds18b20_new_device_from_enumeration(&my_device, &my_cfg, &ds18b20_handle);
    ds18b20_trigger_temperature_conversion_for_all(onewire_bus);
}

void read_battery_voltage()
{
    adc_oneshot_unit_handle_t adc1_handle;
    adc_oneshot_unit_init_cfg_t init_config1 = {.unit_id = ADC_UNIT_1};
    adc_oneshot_new_unit(&init_config1, &adc1_handle);

    adc_oneshot_chan_cfg_t config = {
        .bitwidth = ADC_BITWIDTH_DEFAULT,
        .atten = ADC_ATTEN_DB_12,
    };
    adc_oneshot_config_channel(adc1_handle, ADC_UNIT_1, &config);

    adc_cali_handle_t cali_handle = NULL;
    adc_cali_curve_fitting_config_t cali_config = {
        .unit_id = ADC_UNIT_1,
        .chan = ADC_CHANNEL_0,
        .atten = ADC_ATTEN_DB_12,
        .bitwidth = ADC_BITWIDTH_DEFAULT,
    };
    adc_cali_create_scheme_curve_fitting(&cali_config, &cali_handle);

    int raw;
    if (adc_oneshot_read(adc1_handle, ADC_CHANNEL_0, &raw) != ESP_OK)
    {
        return;
    }

    int voltage_mv = 0;
    if (adc_cali_raw_to_voltage(cali_handle, raw, &voltage_mv) != ESP_OK)
    {
        return;
    }

    voltage = (voltage_mv * 2.0) / 1000.0;
    voltage_rdy = true;

    adc_oneshot_del_unit(adc1_handle);
    adc_cali_delete_scheme_curve_fitting(cali_handle);
    gpio_set_direction(GPIO_NUM_0, GPIO_MODE_DISABLE);
}

static void configure_bme()
{
    i2c_master_bus_config_t i2c_bus_config = {
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .i2c_port = i2c_port,
        .scl_io_num = i2c_gpio_scl,
        .sda_io_num = i2c_gpio_sda,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    i2c_new_master_bus(&i2c_bus_config, &i2c_bus);

    i2c_device_config_t i2c_dev_conf = {
        .scl_speed_hz = 10000,
        .device_address = BME280_I2C_ADDR_PRIM,
    };
    i2c_master_bus_add_device(i2c_bus, &i2c_dev_conf, &bme_handle);

    bmx_sensor.intf = BME280_I2C_INTF;
    bmx_sensor.read = bmx_i2c_read;
    bmx_sensor.write = bmx_i2c_write;
    bmx_sensor.delay_us = light_sleep;
    bmx_sensor.intf_ptr = bme_handle;

    bme280_init(&bmx_sensor);

    struct bme280_settings settings;
    bme280_get_sensor_settings(&settings, &bmx_sensor);

    settings.osr_h = BME280_OVERSAMPLING_1X;
    settings.osr_p = BME280_OVERSAMPLING_1X;
    settings.osr_t = BME280_OVERSAMPLING_1X;
    settings.filter = BME280_FILTER_COEFF_OFF;
    uint8_t settings_sel = BME280_SEL_OSR_PRESS | BME280_SEL_OSR_TEMP | BME280_SEL_OSR_HUM | BME280_SEL_FILTER;
    bme280_set_sensor_settings(settings_sel, &settings, &bmx_sensor);
    bme280_set_sensor_mode(BME280_POWERMODE_FORCED, &bmx_sensor);
}

#if CONFIG_DEBUG_HTTP_CLIENT
esp_err_t _http_event_handler(esp_http_client_event_t *evt)
{
    if (evt->event_id == HTTP_EVENT_ON_DATA)
    {
        printf("Error Response: %.*s\n", evt->data_len, (char *)evt->data);
    }
    return ESP_OK;
}
#endif

void send_metrics()
{
    ESP_LOGD(TAG, "prepare JSON data for monitoring");
    cJSON *root = cJSON_CreateObject();

    cJSON *labels = cJSON_AddObjectToObject(root, "labels");
#if CONFIG_MONITORING_LABEL_LOCATION_IS_EMPTY
#error "location label is mandatory"
#endif
    cJSON_AddStringToObject(labels, "location", CONFIG_MONITORING_LABEL_LOCATION);
    cJSON_AddStringToObject(labels, "room", "теплица");
    if (b_tmp_metric)
    {
        cJSON_AddBoolToObject(labels, "debug", cJSON_True);
    }
    cJSON *metrics = cJSON_AddArrayToObject(root, "metrics");

    if (bme_rdy)
    {
        cJSON *bme_labels = cJSON_CreateObject();
        cJSON_AddStringToObject(bme_labels, "sensor", "BME280");
        cJSON_AddStringToObject(bme_labels, "target", "воздух");

        cJSON *bme_temp_metric = cJSON_CreateObject();
        cJSON_AddItemToObject(bme_temp_metric, "labels", cJSON_Duplicate(bme_labels, true));
        cJSON_AddStringToObject(bme_temp_metric, "name", "temperature");
        cJSON_AddNumberToObject(bme_temp_metric, "value", bme_data.temperature);
        cJSON_AddItemToArray(metrics, bme_temp_metric);

        cJSON *bme_pressure_metric = cJSON_CreateObject();
        cJSON_AddItemToObject(bme_pressure_metric, "labels", cJSON_Duplicate(bme_labels, true));
        cJSON_AddStringToObject(bme_pressure_metric, "name", "air_pressure");
        cJSON_AddNumberToObject(bme_pressure_metric, "value", bme_data.pressure);
        cJSON_AddItemToArray(metrics, bme_pressure_metric);

        cJSON *bme_humidity_metric = cJSON_CreateObject();
        cJSON_AddItemToObject(bme_humidity_metric, "labels", cJSON_Duplicate(bme_labels, true));
        cJSON_AddStringToObject(bme_humidity_metric, "name", "relative_humidity");
        cJSON_AddNumberToObject(bme_humidity_metric, "value", bme_data.humidity);
        cJSON_AddItemToArray(metrics, bme_humidity_metric);

        cJSON_Delete(bme_labels);
    }

    if (voltage_rdy)
    {
        cJSON *voltage_labels = cJSON_CreateObject();
        cJSON_AddStringToObject(voltage_labels, "sensor", "ESP32C6");
        cJSON_AddStringToObject(voltage_labels, "target", "battery");
        cJSON *metric_voltage = cJSON_CreateObject();
        cJSON_AddItemToObject(metric_voltage, "labels", voltage_labels);
        cJSON_AddStringToObject(metric_voltage, "name", "voltage");
        cJSON_AddNumberToObject(metric_voltage, "value", voltage);
        cJSON_AddStringToObject(metric_voltage, "type", "IGAUGE");
        cJSON_AddItemToArray(metrics, metric_voltage);
    }

    if (soil_rdy)
    {
        cJSON *ds_labels = cJSON_CreateObject();
        cJSON_AddStringToObject(ds_labels, "sensor", "DS18B20");
        cJSON_AddStringToObject(ds_labels, "target", "почва");
        cJSON *ds_temp_metric = cJSON_CreateObject();
        cJSON_AddItemToObject(ds_temp_metric, "labels", ds_labels);
        cJSON_AddStringToObject(ds_temp_metric, "name", "temperature");
        cJSON_AddNumberToObject(ds_temp_metric, "value", soil_temperature);
        cJSON_AddItemToArray(metrics, ds_temp_metric);
    }

    cJSON *metric_uptime = cJSON_CreateObject();
    cJSON_AddStringToObject(metric_uptime, "name", "uptime");
    cJSON_AddNumberToObject(metric_uptime, "value", (rtc_total_uptime_us + esp_timer_get_time()) / 1000000);
    cJSON_AddStringToObject(metric_uptime, "type", "IGAUGE");
    cJSON_AddItemToArray(metrics, metric_uptime);

    char *post_data = cJSON_PrintUnformatted(root);

    // 3. Настройка HTTP клиента
    esp_http_client_config_t config = {
        .method = HTTP_METHOD_POST,
        .transport_type = HTTP_TRANSPORT_OVER_SSL,
        .host = "monitoring.api.cloud.yandex.net",
        .path = "/monitoring/v2/data/write",
        .query = ("service=custom&folderId=" CONFIG_MONITORING_FOLDER),
#if CONFIG_DEBUG_HTTP_CLIENT
        .event_handler = _http_event_handler,
#endif
    };
    esp_http_client_handle_t client = esp_http_client_init(&config);

    // Установка заголовков
    esp_http_client_set_header(client, "Content-Type", "application/json");
    esp_http_client_set_header(client, "Authorization", ("Bearer " CONFIG_MONITORING_TOKEN));

    // Установка тела запроса
    esp_http_client_set_post_field(client, post_data, strlen(post_data));

    // 4. Выполнение запроса
    ESP_LOGI(TAG, "Send data to monitoing");
    esp_err_t err = esp_http_client_perform(client);
    if (err == ESP_OK)
    {
        ESP_LOGI(TAG, "Status = %d", esp_http_client_get_status_code(client));
    }
    else
    {
        ESP_LOGE(TAG, "Request to monitoring failed %d", err);
    }

    free(post_data);
    cJSON_Delete(root);
    esp_http_client_cleanup(client);
}

void read_bme_temperature_and_standby()
{
    if (bme280_get_sensor_data(BME280_ALL, &bme_data, &bmx_sensor) == BME280_OK)
    {
        bme_rdy = true;
    }
    bme280_set_sensor_mode(BME280_POWERMODE_SLEEP, &bmx_sensor);

    if (i2c_bus != NULL)
    {
        i2c_master_bus_rm_device(bme_handle);
        i2c_del_master_bus(i2c_bus);
    }

    gpio_set_direction(i2c_gpio_sda, GPIO_MODE_DISABLE);
    gpio_set_pull_mode(i2c_gpio_sda, GPIO_FLOATING);

    gpio_set_direction(i2c_gpio_scl, GPIO_MODE_DISABLE);
    gpio_set_pull_mode(i2c_gpio_scl, GPIO_FLOATING);
}

void read_ds18b20_temperature_and_standby()
{
    if (ds18b20_get_temperature(ds18b20_handle, &soil_temperature) == ESP_OK)
    {
        soil_rdy = true;
    }
    ds18b20_del_device(ds18b20_handle);
    onewire_bus_del(onewire_bus);
    gpio_set_direction(GPIO_NUM_1, GPIO_MODE_DISABLE);
}

void app_main(void)
{
    esp_sleep_wakeup_cause_t cause = esp_sleep_get_wakeup_cause();
    if (cause == ESP_SLEEP_WAKEUP_TIMER)
    {
        rtc_total_uptime_us += SLEEP_TIME_SEC * 1000000ULL;
    }
    else
    {
        rtc_total_uptime_us = 0;
    }

    bme_rdy = false;
    soil_rdy = false;
    voltage_rdy = false;

    wifi_init_nvs();
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());

    configure_1wire();
    configure_bme();

#if CONFIG_DEBUG_HTTP_CLIENT
    esp_log_level_set("HTTP_CLIENT", ESP_LOG_VERBOSE);
#endif

    light_sleep(20000, NULL);
    read_bme_temperature_and_standby();

    light_sleep(73000, NULL);
    read_ds18b20_temperature_and_standby();

    wifi_init_sta();
    read_battery_voltage();
    if (is_connected())
    {
        send_metrics();
    }

    stop_wifi();
    esp_sleep_enable_timer_wakeup(SLEEP_TIME_SEC * 1000000ULL);
    ESP_LOGI(TAG, "Entering deep sleep...");
    rtc_total_uptime_us += esp_timer_get_time();
    esp_deep_sleep_start();
}
