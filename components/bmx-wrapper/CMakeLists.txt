set(srcs "bmx_hal.c")
set(include_dirs ".")

if(CONFIG_SENSOR_BME280)
    list(APPEND srcs "vendor/BME280_SensorAPI/bme280.c")
    list(APPEND include_dirs "vendor/BME280_SensorAPI")
elseif(CONFIG_SENSOR_BMP580)
    list(APPEND srcs "vendor/BMP5_SensorAPI/bmp5.c")
    list(APPEND include_dirs "vendor/BMP5_SensorAPI")
endif()

idf_component_register(
    SRCS ${srcs}
    INCLUDE_DIRS ${include_dirs}
    REQUIRES esp_driver_i2c
)
