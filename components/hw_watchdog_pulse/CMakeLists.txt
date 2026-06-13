idf_component_register(SRCS "hw_watchdog_pulse.cc"
                    INCLUDE_DIRS "include"
                    REQUIRES driver esp_timer common_include)
