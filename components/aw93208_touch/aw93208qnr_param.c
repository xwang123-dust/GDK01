/*
* aw93208qnr_param.c
* Copyright : ©2023 Shanghai Awinic Technology Co., Ltd. All Rights Reserved
* Description: This file is init param of touch ic.
*/

#include "aw93208qnr_param.h"
// #include "aw93208qnr.h"


uint32_t aw_9xx0x_reg_data[PARAM_REG_BUF_MAX] = { 0 };
static AW_CS_CH_S g_cs_ch_select = { 0 };
static AW_SLIDER_CH_S g_slider_ch_cfg = { 0 };
static REG_CFG_ADDR_S g_reg_cfg_addr = { 0 };
static REG_CFG_DATA_S g_reg_cfg_data = { 0 };

//Desc : aw get cs ch struct func
static AW_CS_CH_S *aw_get_cs_ch_func(void)
{
	return &g_cs_ch_select;
}

//Desc : aw get slider ch func
static AW_SLIDER_CH_S *aw_get_slider_ch_func(void)
{
	return &g_slider_ch_cfg;
}

// //Desc : aw get cs ch struct func
// static AW_PARRAM_INIT_CFG *aw_get_param_init_func(void)
// {
// 	return &g_param_init_cfg;
// }

//Desc : aw get reg cfg addr func
static REG_CFG_ADDR_S *aw_get_reg_addr_func(void)
{
	return &g_reg_cfg_addr;
}

//Desc : aw get reg cfg data func
static REG_CFG_DATA_S *aw_get_reg_data_func(void)
{
	return &g_reg_cfg_data;
}

//Desc : aw register addr and data set config in arr
static void aw_reg_addr_data_cfg(void)
{
	uint16_t i = 0;
	REG_CFG_ADDR_S *p_reg_cfg_addr = aw_get_reg_addr_func();
	REG_CFG_DATA_S *p_reg_cfg_data = aw_get_reg_data_func();

	if ((p_reg_cfg_addr != NULL) &&  (p_reg_cfg_data != NULL)) {
		aw_9xx0x_reg_data[0] = p_reg_cfg_addr->addr_scan_ctrl0;
		aw_9xx0x_reg_data[1] = p_reg_cfg_data->data_scan_ctrl0;
		for (i = 0; i < CH_NUM_MAX; i++) {
			aw_9xx0x_reg_data[2 + PER_GROUP_PARAM_NUM*i] = p_reg_cfg_addr->addr_afe_cfg0[i];
			aw_9xx0x_reg_data[3 + PER_GROUP_PARAM_NUM*i] = p_reg_cfg_data->data_afe_cfg0[i];
			aw_9xx0x_reg_data[4 + PER_GROUP_PARAM_NUM*i] = p_reg_cfg_addr->addr_touch_th_x[i];
			aw_9xx0x_reg_data[5 + PER_GROUP_PARAM_NUM*i] = p_reg_cfg_data->data_touch_th_x[i];
			aw_9xx0x_reg_data[6 + PER_GROUP_PARAM_NUM*i] = p_reg_cfg_addr->addr_touch_th_y[i];
			aw_9xx0x_reg_data[7 + PER_GROUP_PARAM_NUM*i] = p_reg_cfg_data->data_touch_th_y[i];
			aw_9xx0x_reg_data[8 + PER_GROUP_PARAM_NUM*i] = p_reg_cfg_addr->addr_leave_th_x[i];
			aw_9xx0x_reg_data[9 + PER_GROUP_PARAM_NUM*i] = p_reg_cfg_data->data_leave_th_x[i];
			aw_9xx0x_reg_data[10 + PER_GROUP_PARAM_NUM*i] = p_reg_cfg_addr->addr_leave_th_y[i];
			aw_9xx0x_reg_data[11 + PER_GROUP_PARAM_NUM*i] = p_reg_cfg_data->data_leave_th_y[i];
			aw_9xx0x_reg_data[12 + PER_GROUP_PARAM_NUM*i] = p_reg_cfg_addr->addr_button_cfg0[i];
			aw_9xx0x_reg_data[13 + PER_GROUP_PARAM_NUM*i] = p_reg_cfg_data->data_button_cfg0[i];
			aw_9xx0x_reg_data[14 + PER_GROUP_PARAM_NUM*i] = p_reg_cfg_addr->addr_button_cfg1[i];
			aw_9xx0x_reg_data[15 + PER_GROUP_PARAM_NUM*i] = p_reg_cfg_data->data_button_cfg1[i];
			aw_9xx0x_reg_data[16 + PER_GROUP_PARAM_NUM*i] = p_reg_cfg_addr->addr_longpresss_cfg0[i];
			aw_9xx0x_reg_data[17 + PER_GROUP_PARAM_NUM*i] = p_reg_cfg_data->data_longpresss_cfg0[i];
			aw_9xx0x_reg_data[18 + PER_GROUP_PARAM_NUM*i] = p_reg_cfg_addr->addr_longpresss_cfg1[i];
			aw_9xx0x_reg_data[19 + PER_GROUP_PARAM_NUM*i] = p_reg_cfg_data->data_longpresss_cfg1[i];
			aw_9xx0x_reg_data[20 + PER_GROUP_PARAM_NUM*i] = p_reg_cfg_addr->addr_pos_cal_x[i];
			aw_9xx0x_reg_data[21 + PER_GROUP_PARAM_NUM*i] = p_reg_cfg_data->data_pos_cal_x[i];
			aw_9xx0x_reg_data[22 + PER_GROUP_PARAM_NUM*i] = p_reg_cfg_addr->addr_pos_cal_y[i];
			aw_9xx0x_reg_data[23 + PER_GROUP_PARAM_NUM*i] = p_reg_cfg_data->data_pos_cal_y[i];
			aw_9xx0x_reg_data[24 + PER_GROUP_PARAM_NUM*i] = p_reg_cfg_addr->addr_sld_cfg[i];
			aw_9xx0x_reg_data[25 + PER_GROUP_PARAM_NUM*i] = p_reg_cfg_data->data_sld_cfg[i];
			aw_9xx0x_reg_data[26 + PER_GROUP_PARAM_NUM*i] = p_reg_cfg_addr->addr_sld_limit_th[i];
			aw_9xx0x_reg_data[27 + PER_GROUP_PARAM_NUM*i] = p_reg_cfg_data->data_sld_limit_th[i];
		}
	}
}

//Desc : aw register data splicing
static void aw_reg_data_cfg(REG_CFG_STRUCT *reg_config_struct)
{
	uint16_t i = 0;
	uint32_t channel_en = 0;
	REG_CFG_DATA_S *p_reg_cfg_data = aw_get_reg_data_func();

	if (p_reg_cfg_data != NULL) {
		for (i = 0; i < CH_NUM_MAX; i++) {
			channel_en |= (reg_config_struct->reg_scan_ctrl0.field_chen_ch[i] << i);
		}
		p_reg_cfg_data->data_scan_ctrl0 = ((reg_config_struct->reg_scan_ctrl0.field_scan_period / 2) << AFE_SCANPERIOD_POS) | channel_en | (channel_en << 8);
		for (i = 0; i < CH_NUM_MAX; i++) {
			p_reg_cfg_data->data_afe_cfg0[i] = AFE_AFECFG0_CH0_DEFAULT | (MEASURED_INPUT << ((reg_config_struct->reg_afe_cfg0[i].field_cs_sel[0] - 1) * 2));
			p_reg_cfg_data->data_touch_th_x[i] = reg_config_struct->reg_touch_th_x[i].field_touch_th_x;
			p_reg_cfg_data->data_leave_th_x[i] = reg_config_struct->reg_leave_th_x[i].field_leave_th_x;
			p_reg_cfg_data->data_touch_th_y[i] = reg_config_struct->reg_touch_th_y[i].field_touch_th_y;
			p_reg_cfg_data->data_leave_th_y[i] = reg_config_struct->reg_leave_th_y[i].field_leave_th_y;
			p_reg_cfg_data->data_button_cfg0[i] = ((reg_config_struct->reg_button_cfg0[i].field_irq_en << CAP_TOUCH_IRQ_EN_SLD0_POS) |
								(reg_config_struct->reg_button_cfg0[i].field_ctl_func << CAP_CONTROL_FUNC_SLD0_POS) |
								(reg_config_struct->reg_button_cfg0[i].field_touch_deb_th << CAP_TOUCH_DEB_TH_SLD0_POS) |
								(reg_config_struct->reg_button_cfg0[i].field_ch_num_y << CAP_CHANNEL_NUM_Y_SLD0_POS) |
								(reg_config_struct->reg_button_cfg0[i].field_ch_num_x << CAP_CHANNEL_NUM_X_SLD0_POS) |
								(reg_config_struct->reg_button_cfg0[i].field_start_index << CAP_START_INDEX_SLD0_POS));
			p_reg_cfg_data->data_button_cfg1[i] = ((reg_config_struct->reg_button_cfg1[i].field_touch_time_period << CAP_TOUCH_TIME_PERIOD_SLD0_POS) |
								reg_config_struct->reg_button_cfg1[i].field_click_interval);
			p_reg_cfg_data->data_longpresss_cfg0[i] = ((reg_config_struct->reg_longpresss_cfg0[i].field_longpress_th2 << CAP_LONG_LONG_PRESS_TH_SLD0_POS) |
								    reg_config_struct->reg_longpresss_cfg0[i].field_longpress_th1);
			p_reg_cfg_data->data_longpresss_cfg1[i] = reg_config_struct->reg_longpresss_cfg1[i].field_longpress_th3;
			p_reg_cfg_data->data_pos_cal_x[i] = reg_config_struct->reg_pos_cal_x[i].field_pos_cal_th_x;
			p_reg_cfg_data->data_pos_cal_y[i] = reg_config_struct->reg_pos_cal_y[i].field_pos_cal_th_y;
			p_reg_cfg_data->data_sld_cfg[i] = ((reg_config_struct->reg_sld_cfg[i].field_move_recip_th << CAP_MOVE_RECIP_TH_SLD0_POS) |
							   (reg_config_struct->reg_sld_cfg[i].field_spe_linear_en << CAP_SPE_LINEAR_EN_SLD0_POS) |
							   (reg_config_struct->reg_sld_cfg[i].field_con_sld_en << CAP_CONTINUE_SLD_EN_SLD0_POS) |
							   (reg_config_struct->reg_sld_cfg[i].field_con_sld_mode << CAP_CONTINUE_SLD_MODE_SLD0_POS) |
							   (reg_config_struct->reg_sld_cfg[i].field_sld_type << CAP_SLD_TYPE_SLD0_POS));
			p_reg_cfg_data->data_sld_limit_th[i] = ((reg_config_struct->reg_sld_limit_th[i].field_sld_limit_th_y << CAP_SLD_LIMIT_TH_Y_SLD0_POS) |
								 reg_config_struct->reg_sld_limit_th[i].field_sld_limit_th_x);
		}
	}
}

//Desc : aw register addr config
 static void aw_reg_addr_cfg(void)
{
	uint16_t i = 0;
	REG_CFG_ADDR_S *p_reg_cfg_addr = aw_get_reg_addr_func();

	if (p_reg_cfg_addr != NULL) {
		p_reg_cfg_addr->addr_scan_ctrl0 = REG_SCAN_CTRL_ADDR;
		for (i = 0; i < CH_NUM_MAX; i++) {
			p_reg_cfg_addr->addr_afe_cfg0[i] = REG_AFE_CFG0_ADDR + AFE_CH_ADDR_INTERVAL * i;
			p_reg_cfg_addr->addr_touch_th_x[i] = REG_TOUCH_TH_X_ADDR + CAP_CH_ADDR_INTERVAL * i + CAP_CTRL_BASE_ADDR;
			p_reg_cfg_addr->addr_leave_th_x[i] = REG_TOUCH_TH_Y_ADDR + CAP_CH_ADDR_INTERVAL * i + CAP_CTRL_BASE_ADDR;
			p_reg_cfg_addr->addr_touch_th_y[i] = REG_LEAVE_TH_X_ADDR + CAP_CH_ADDR_INTERVAL * i + CAP_CTRL_BASE_ADDR;
			p_reg_cfg_addr->addr_leave_th_y[i] = REG_LEAVE_TH_Y_ADDR + CAP_CH_ADDR_INTERVAL * i + CAP_CTRL_BASE_ADDR;
			p_reg_cfg_addr->addr_button_cfg0[i] = REG_BTN_CFG0_ADDR + CAP_CH_ADDR_INTERVAL * i + CAP_CTRL_BASE_ADDR;
			p_reg_cfg_addr->addr_button_cfg1[i] = REG_BTN_CFG1_ADDR + CAP_CH_ADDR_INTERVAL * i + CAP_CTRL_BASE_ADDR;
			p_reg_cfg_addr->addr_longpresss_cfg0[i] = REG_LONGPRESS_CFG0_ADDR + CAP_CH_ADDR_INTERVAL * i + CAP_CTRL_BASE_ADDR;
			p_reg_cfg_addr->addr_longpresss_cfg1[i] = REG_LONGPRESS_CFG1_ADDR + CAP_CH_ADDR_INTERVAL * i + CAP_CTRL_BASE_ADDR;
			p_reg_cfg_addr->addr_pos_cal_x[i] = REG_POS_CALCU_TH_X_ADDR + CAP_CH_ADDR_INTERVAL * i + CAP_CTRL_BASE_ADDR;
			p_reg_cfg_addr->addr_pos_cal_y[i] = REG_POS_CALCU_TH_Y_ADDR + CAP_CH_ADDR_INTERVAL * i + CAP_CTRL_BASE_ADDR;
			p_reg_cfg_addr->addr_sld_cfg[i] = REG_SLD_CFG_ADDR + CAP_CH_ADDR_INTERVAL * i + CAP_CTRL_BASE_ADDR;
			p_reg_cfg_addr->addr_sld_limit_th[i] = REG_SLD_LIMIT_TH_ADDR + CAP_CH_ADDR_INTERVAL * i + CAP_CTRL_BASE_ADDR;
		}
	}
}

static void aw_slider_ch_parse(AW_PARRAM_INIT_CFG *param_init_struct)
{
	uint8_t i = 0;
	uint8_t j = 0;
	uint8_t channel_num = 0;
	AW_SLIDER_CH_S *g_slider_ch_cfg = aw_get_slider_ch_func();

	for (i = 0; i < PAD_NUM_MAX; i++) {
		if ((param_init_struct->widget_cfg[i].widget_type != NO_TYPE) &&
			(param_init_struct->widget_cfg[i].widget_type < WIDGET_MAX)) {
			for (j = 0; j < PAD_NUM_MAX; j++) {
				if ((param_init_struct->widget_cfg[i].x_pad_cs_sel[j] != 0)
					&& (param_init_struct->widget_cfg[i].x_pad_cs_sel[j] < AW_CS_MAX)) {
						g_slider_ch_cfg->slider_cfg[i].slider_en = AW_TRUE;
						g_slider_ch_cfg->slider_cfg[i].cs_num_x++;
						g_slider_ch_cfg->slider_cfg[i].start_ch = channel_num;
				}
				if (param_init_struct->widget_cfg[i].widget_type == TWO_D_SLIDER) {
					if ((param_init_struct->widget_cfg[i].y_pad_cs_sel[j] != 0)
						&& (param_init_struct->widget_cfg[i].y_pad_cs_sel[j] < AW_CS_MAX)) {
						g_slider_ch_cfg->slider_cfg[i].slider_en = AW_TRUE;
						g_slider_ch_cfg->slider_cfg[i].cs_num_y++;
						g_slider_ch_cfg->slider_cfg[i].start_ch = channel_num;
					}
				}
			}
			channel_num += (g_slider_ch_cfg->slider_cfg[i].cs_num_x + g_slider_ch_cfg->slider_cfg[i].cs_num_y);
		}
	}
}

static void aw_cs_channel_parse(AW_PARRAM_INIT_CFG *param_init_struct)
{
	uint8_t i = 0;
	uint8_t j = 0;
	uint8_t k = 0;
	AW_CS_CH_S *p_cs_ch_s = aw_get_cs_ch_func();

	for (i = 0; i < PAD_NUM_MAX; i++) {
		if ((param_init_struct->widget_cfg[i].widget_type != NO_TYPE) &&
			(param_init_struct->widget_cfg[i].widget_type < WIDGET_MAX)) {
			if (param_init_struct->widget_cfg[i].widget_type == CV_FORCE) {
			} else {
				for (j = 0; j < PAD_NUM_MAX; j++) {
					if ((param_init_struct->widget_cfg[i].x_pad_cs_sel[j] != 0)
						&& (param_init_struct->widget_cfg[i].x_pad_cs_sel[j] < AW_CS_MAX)) {
							p_cs_ch_s->cs_select[k].ch_en = CH_EN;
							p_cs_ch_s->cs_select[k].ch_type = param_init_struct->widget_cfg[i].widget_type;
							p_cs_ch_s->cs_select[k].ch_num = k;
							p_cs_ch_s->cs_select[k].cs_num++;
							if (param_init_struct->widget_cfg[i].widget_type == CV_FORCE) {
							} else {
								p_cs_ch_s->cs_select[k].cs_pin[0] = param_init_struct->widget_cfg[i].x_pad_cs_sel[j];
							}
							k += 1;
						}
					}
					for (j = 0; j < PAD_NUM_MAX; j++) {
					if (param_init_struct->widget_cfg[i].widget_type == TWO_D_SLIDER) {
						if ((param_init_struct->widget_cfg[i].y_pad_cs_sel[j] != 0)
							&& (param_init_struct->widget_cfg[i].y_pad_cs_sel[j] < AW_CS_MAX)) {
							p_cs_ch_s->cs_select[k].ch_en = CH_EN;
							p_cs_ch_s->cs_select[k].ch_type = param_init_struct->widget_cfg[i].widget_type;
							p_cs_ch_s->cs_select[k].ch_num = k;
							p_cs_ch_s->cs_select[k].cs_num++;
							if (param_init_struct->widget_cfg[i].widget_type == CV_FORCE) {
							} else {
								p_cs_ch_s->cs_select[k].cs_pin[0] = param_init_struct->widget_cfg[i].y_pad_cs_sel[j];
							}
							k += 1;
						}
					}
				}
			}
		}
	}
}

//Desc : aw param init
static void aw_param_init(AW_PARRAM_INIT_CFG *param_init_struct)
{
	uint8_t i = 0;
	uint8_t j = 0;
	REG_CFG_STRUCT reg_cfg_struct;

	AW_CS_CH_S *p_cs_ch_s = aw_get_cs_ch_func();
	AW_SLIDER_CH_S *p_slider_ch_cfg = aw_get_slider_ch_func();

	// reg_scan_ctrl0
	reg_cfg_struct.reg_scan_ctrl0.field_scan_period = param_init_struct->scan_period;
	// cs ch parse
	aw_cs_channel_parse(param_init_struct);
	// slider start channel parse
	aw_slider_ch_parse(param_init_struct);
	if ((p_cs_ch_s == NULL) || (p_slider_ch_cfg == NULL)) {
		// log show
		return;
	}
	for (i = 0; i < PAD_NUM_MAX; i++) {
		reg_cfg_struct.reg_scan_ctrl0.field_chen_ch[i] = p_cs_ch_s->cs_select[i].ch_en;
		for (j = 0; j < PAD_NUM_MAX; j++)
			reg_cfg_struct.reg_afe_cfg0[i].field_cs_sel[j] = p_cs_ch_s->cs_select[i].cs_pin[j];
		// reg_touch_th_x
		reg_cfg_struct.reg_touch_th_x[i].field_touch_th_x = param_init_struct->widget_cfg[i].x_touch_TH;
		// reg_leave_th_x
		reg_cfg_struct.reg_leave_th_x[i].field_leave_th_x = DEFAULT_REG_LEAVE_TH_X;
		// reg_touch_th_y
		reg_cfg_struct.reg_touch_th_y[i].field_touch_th_y = param_init_struct->widget_cfg[i].y_touch_TH;
		// reg_leave_th_y
		reg_cfg_struct.reg_leave_th_y[i].field_leave_th_y = DEFAULT_REG_LEAVE_TH_Y;
		// reg_button_cfg0
		reg_cfg_struct.reg_button_cfg0[i].field_ctl_func = (1 << (param_init_struct->widget_cfg[i].widget_type - 1));
		reg_cfg_struct.reg_button_cfg0[i].field_touch_deb_th = DEFAULT_FIELD_TOUCH_DEB_TH;
		reg_cfg_struct.reg_button_cfg0[i].field_ch_num_y = p_slider_ch_cfg->slider_cfg[i].cs_num_y;
		reg_cfg_struct.reg_button_cfg0[i].field_ch_num_x = p_slider_ch_cfg->slider_cfg[i].cs_num_x;
		reg_cfg_struct.reg_button_cfg0[i].field_start_index = p_slider_ch_cfg->slider_cfg[i].start_ch; // parse start channel
		// reg_button_cfg1
		reg_cfg_struct.reg_button_cfg1[i].field_touch_time_period = param_init_struct->scan_period;
		reg_cfg_struct.reg_button_cfg1[i].field_click_interval = param_init_struct->widget_cfg[i].click_interval;
		// reg_longpresss_cfg0
		reg_cfg_struct.reg_longpresss_cfg0[i].field_longpress_th1 = param_init_struct->widget_cfg[i].long_press_TH1;
		reg_cfg_struct.reg_longpresss_cfg0[i].field_longpress_th2 = param_init_struct->widget_cfg[i].long_press_TH2;
		reg_cfg_struct.reg_longpresss_cfg1[i].field_longpress_th3 = param_init_struct->widget_cfg[i].long_press_TH3;
		// reg_pos_cal_x
		reg_cfg_struct.reg_pos_cal_x[i].field_pos_cal_th_x = param_init_struct->widget_cfg[i].x_pos_calu_TH;
		// reg_pos_cal_y
		reg_cfg_struct.reg_pos_cal_y[i].field_pos_cal_th_y = param_init_struct->widget_cfg[i].y_pos_calu_TH;
		// reg_sld_cfg
		reg_cfg_struct.reg_sld_cfg[i].field_move_recip_th = DEFAULT_FIELD_MOVE_RECIP_TH;
		reg_cfg_struct.reg_sld_cfg[i].field_spe_linear_en = DEFAULT_FIELD_SPE_LINEAR_EN;
		reg_cfg_struct.reg_sld_cfg[i].field_con_sld_en = DEFAULT_FIELD_CON_SLD_EN;
		reg_cfg_struct.reg_sld_cfg[i].field_con_sld_mode = DEFAULT_FIELD_CON_SLD_MODE;
		reg_cfg_struct.reg_sld_cfg[i].field_sld_type = (param_init_struct->widget_cfg[i].widget_type - 1);
		// reg_sld_limit_th
		reg_cfg_struct.reg_sld_limit_th[i].field_sld_limit_th_x = param_init_struct->widget_cfg[i].x_Mini_distance_TH;
		reg_cfg_struct.reg_sld_limit_th[i].field_sld_limit_th_y = param_init_struct->widget_cfg[i].y_Mini_distance_TH;
	}
	aw_reg_addr_cfg();
	aw_reg_data_cfg(&reg_cfg_struct);
	aw_reg_addr_data_cfg();
}


void aw_widget_cfg(void)
{
	return;
	AW_PARRAM_INIT_CFG slider_init_structure = {0};

	// pub scanperiod cfg
	slider_init_structure.scan_period = MS_20;

	// single widget cfg
	// first widget cfg example: button
	slider_init_structure.widget_cfg[0].widget_type = BUTTON;
	slider_init_structure.widget_cfg[0].x_pad_cs_sel[0] = AW_CS0;
	slider_init_structure.widget_cfg[0].x_touch_TH = 500000;
	slider_init_structure.widget_cfg[0].click_interval = 500;
	slider_init_structure.widget_cfg[0].long_press_TH1 = 2000;
	slider_init_structure.widget_cfg[0].long_press_TH2 = 3000;
	slider_init_structure.widget_cfg[0].long_press_TH3 = 4000;

	// second widget cfg example: 1D slider
	slider_init_structure.widget_cfg[1].widget_type = ONE_D_SLIDER;
	slider_init_structure.widget_cfg[1].x_pad_cs_sel[0] = AW_CS1;
	slider_init_structure.widget_cfg[1].x_pad_cs_sel[1] = AW_CS2;
	slider_init_structure.widget_cfg[1].x_pad_cs_sel[2] = AW_CS3;
	slider_init_structure.widget_cfg[1].x_touch_TH = 500000;
	slider_init_structure.widget_cfg[1].x_pos_calu_TH = 500000;
	slider_init_structure.widget_cfg[1].x_Mini_distance_TH = 0;
	slider_init_structure.widget_cfg[1].click_interval = 500;
	slider_init_structure.widget_cfg[1].long_press_TH1 = 2000;
	slider_init_structure.widget_cfg[1].long_press_TH2 = 3000;
	slider_init_structure.widget_cfg[1].long_press_TH3 = 4000;

	aw_param_init(&slider_init_structure);
}
