#ifndef PLANT_LIGHT_POLICY_H
#define PLANT_LIGHT_POLICY_H

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    uint16_t on_minute;
    uint16_t off_minute;
    bool automatic;
} PlantLightSettings;

bool plant_light_settings_valid(const PlantLightSettings *settings);
bool plant_light_should_be_on(const PlantLightSettings *settings, bool clock_ready,
                              unsigned minute_of_day, bool manual_on);

#endif
