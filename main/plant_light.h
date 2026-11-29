#ifndef PLANT_LIGHT_H
#define PLANT_LIGHT_H

#include "esp_err.h"
#include "plant_light_policy.h"

typedef struct {
    PlantLightSettings settings;
    bool clock_ready;
    bool output_on;
    char local_time[16];
} PlantLightStatus;

esp_err_t plant_light_gpio_init(void);
// Call after NVS initialization and before starting the local web server.
esp_err_t plant_light_init(void);
// Call after the station has acquired an IP address; does not wait for time.
esp_err_t plant_light_start_sntp(void);
PlantLightStatus plant_light_get_status(void);
esp_err_t plant_light_save(const PlantLightSettings *settings);
esp_err_t plant_light_set_manual(bool on);

#endif
