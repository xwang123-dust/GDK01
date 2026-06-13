if(CONFIG_DUALEYE_BMM350_ENABLE)
    idf_component_register(SRCS "bmm350.c" "bmm350_sensor.cc"
                        INCLUDE_DIRS "include"
                                     "../common_include/include"
                                     "${IDF_PATH}/components/esp_driver_i2c/include"
                        PRIV_INCLUDE_DIRS "${CMAKE_CURRENT_LIST_DIR}/../common_include/include"
                                          "${IDF_PATH}/components/esp_driver_i2c/include"
                        REQUIRES common_include driver esp_driver_i2c
                        PRIV_REQUIRES common_include esp_driver_i2c)
else()
    idf_component_register()
endif()
