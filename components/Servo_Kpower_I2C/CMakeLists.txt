idf_component_register(SRCS "Servo_Kpower_I2C.cc"
                    INCLUDE_DIRS "include"
                    REQUIRES common_include driver)

# Pull in espressif/servo headers and library when available.
# This keeps compatibility with builds where the managed component is absent.
idf_component_optional_requires(PRIVATE "espressif__servo")
