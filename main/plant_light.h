#ifndef PLANT_LIGHT_H
#define PLANT_LIGHT_H

#include "esp_err.h"
#include "plant_light_policy.h"

typedef struct {
    PlantLightSettings settings; // Applied schedule and current (possibly temporary) mode.
    bool saved_automatic; // Mode restored from NVS on restart.
    bool clock_ready;
    bool output_on; // Requested on/off state (target of the fade).
    bool fading;
    uint8_t brightness_percent; // Current PWM duty, not measured light output.
    char local_time[16];
} PlantLightStatus;

esp_err_t plant_light_gpio_init(void);
// Call after NVS initialization and before starting the local web server.
esp_err_t plant_light_init(void);
// Call after the station has acquired an IP address; does not wait for time.
esp_err_t plant_light_start_sntp(void);
PlantLightStatus plant_light_get_status(void);
esp_err_t plant_light_save(const PlantLightSettings *settings);
// Switch the operating mode immediately without writing to NVS.
void plant_light_set_mode(bool automatic);
esp_err_t plant_light_set_manual(bool on);

#endif
