#include <assert.h>
#include "plant_light_policy.h"

int main(void)
{
    PlantLightSettings settings = { .on_minute = 480, .off_minute = 1200, .automatic = true };
    assert(plant_light_settings_valid(&settings));

    // Check every minute in a full day, including exact schedule boundaries.
    for (unsigned minute = 0; minute < 1440; ++minute) {
        bool scheduled = minute >= 480 && minute < 1200;
        assert(plant_light_should_be_on(&settings, true, minute, false) == scheduled);
        assert(plant_light_should_be_on(&settings, true, minute, true) == scheduled);
        assert(!plant_light_should_be_on(&settings, false, minute, true));
    }

    // Manual commands ignore the schedule but never bypass the initial clock gate.
    settings.automatic = false;
    assert(plant_light_should_be_on(&settings, true, 0, true));
    assert(!plant_light_should_be_on(&settings, true, 600, false));
    assert(!plant_light_should_be_on(&settings, false, 600, true));

    // Reject overnight intervals, equal endpoints and out-of-range minutes.
    settings.on_minute = 1200;
    settings.off_minute = 480;
    assert(!plant_light_settings_valid(&settings));
    assert(!plant_light_should_be_on(&settings, true, 600, true));
    settings.off_minute = 1200;
    assert(!plant_light_settings_valid(&settings));
    settings.off_minute = 1440;
    assert(!plant_light_settings_valid(&settings));
    settings.on_minute = 0;
    settings.off_minute = 1439;
    settings.automatic = true;
    assert(plant_light_settings_valid(&settings));
    assert(plant_light_should_be_on(&settings, true, 0, false));
    assert(plant_light_should_be_on(&settings, true, 1438, false));
    assert(!plant_light_should_be_on(&settings, true, 1439, false));
    assert(!plant_light_should_be_on(&settings, true, 1440, false));
    return 0;
}
