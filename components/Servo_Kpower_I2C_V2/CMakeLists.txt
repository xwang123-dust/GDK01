idf_component_register(SRCS "Servo_Kpower_I2C_V2.cc"
                            "servo_kpower_i2c_diag.cc"
                    INCLUDE_DIRS "include"
                    REQUIRES common_include driver)

idf_component_optional_requires(PRIVATE "espressif__servo")
