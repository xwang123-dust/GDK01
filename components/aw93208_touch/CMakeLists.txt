idf_component_register(
    SRCS "aw93208_touch.cc" "aw93208qnr.c" "aw93208qnr_param.c" "aw_cap_log.c"
    INCLUDE_DIRS "include"
    REQUIRES common_include driver
)
