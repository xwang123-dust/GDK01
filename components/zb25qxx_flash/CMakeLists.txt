idf_component_register(SRCS "zb25qxx_flash.c" "zb25qxx_flash_device.cc"
                    INCLUDE_DIRS "include"
                    REQUIRES spi_flash esp_partition driver common_include)
