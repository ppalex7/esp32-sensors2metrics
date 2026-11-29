#include "plant_light_policy.h"

bool plant_light_settings_valid(const PlantLightSettings *settings)
{
    return settings->on_minute < settings->off_minute && settings->off_minute < 24 * 60;
}

bool plant_light_should_be_on(const PlantLightSettings *settings, bool clock_ready,
                              unsigned minute_of_day, bool manual_on)
{
    if (!clock_ready || !plant_light_settings_valid(settings) || minute_of_day >= 24 * 60) {
        return false;
    }
    if (!settings->automatic) {
        return manual_on;
    }
    return minute_of_day >= settings->on_minute && minute_of_day < settings->off_minute;
}
