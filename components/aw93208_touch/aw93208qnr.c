/*
 * aw93208qnr.c
 *
 * BSD 3-Clause License
 *
 * Copyright (c) 2022-2023 AWINIC Technology CO., LTD
 */

#include "aw93208qnr.h"
#include "aw93208qnr_bt_info.h"
#include "aw93208qnr_fw_info.h"
#include "aw93208qnr_param.h"
#include "aw93208qnr_reg.h"
#include <inttypes.h>

#define AW93208QNR_I2C_NAME 		"aw93208qnr_cap"
#define AW93208QNR_DRIVER_VERSION 		"v1.10.0"
#define AW_INIT_IRQ_DELAY				(30)

static uint8_t old_mode = 0;
static uint32_t hostirqen = 0;
static uint8_t prot_update_fw_flag = 0;
static struct aw93208qnr_func *g_aw93208qnr_func = NULL;
//Interrupt mode is mutually exclusive to polling mode
volatile static uint8_t g_is_need_irq = AW_TRUE;
static uint32_t last_stat0 = 0;

AW_U8 g_air_send_buf[2 * sizeof(AW_S32) * AW_CHANNEL_NUM_MAX] = { 0 };
AW_U8 g_approach_send_buf[sizeof(AW_S32) * AW_CHANNEL_NUM_MAX + 2] = { 0 };

static void aw93208qnr_Global_var_rst_def_val()
{
	old_mode = 0;
	hostirqen = 0;
	prot_update_fw_flag = 0;
	g_is_need_irq = AW_TRUE;
	last_stat0 = 0;
}

static void AW_DELAY(uint32_t ms)
{
	g_aw93208qnr_func->delay(ms);
}

static int32_t i2c_write_seq(uint8_t *buf, uint16_t len)
{
	return g_aw93208qnr_func->i2c_func.i2c_w(buf, (uint32_t)len);
}

static int32_t i2c_read_seq(uint8_t *addr, uint8_t addr_len, uint8_t *r_data, uint16_t r_len)
{
	return g_aw93208qnr_func->i2c_func.i2c_r(addr, addr_len, r_data, r_len);
}
#ifdef WEAR_OPEN_ENABLE
static int32_t aw93208qnr_flash_write(uint32_t *flash_data, uint32_t size)
{
	return g_aw93208qnr_func->flash_func.flash_w(flash_data, (uint32_t)size);
}

static int32_t aw93208qnr_flash_read(uint32_t *flash_data, uint32_t size)
{
	return g_aw93208qnr_func->flash_func.flash_r(flash_data, (uint32_t)size);
}
#endif

static int8_t aw93208qnr_i2c_read(uint16_t reg_addr, uint32_t *reg_data)
{
	uint8_t cnt = 0;
	int32_t status = 0;
	uint8_t addr_buf[2] = { 0 };
	uint8_t reg_val[4] = { 0 };

	addr_buf[0] = (reg_addr >> OFFSET_BIT_8) & 0xff;
	addr_buf[1] = reg_addr & 0xff;

	while (cnt < AW93208QNR_I2C_RETRIES) {
		status = i2c_read_seq(addr_buf, AW_REG_ADDR_LEN, reg_val, AW_REG_DATA_LEN);
		if (status == AW_OK) {
			*reg_data = ((uint32_t)reg_val[0] << OFFSET_BIT_24) | ((uint32_t)reg_val[1] << OFFSET_BIT_16) |
				((uint32_t)reg_val[2] << OFFSET_BIT_8) | ((uint32_t)reg_val[3]);
			return AW_OK;
		} else {
			AWLOGE("reg_addr:0x%x error = %d, cnt = %d", reg_addr, status, cnt);
			AW_DELAY(1);
			cnt++;
		}
	}

		return -AW_ERR;
}

static int8_t aw93208qnr_i2c_write(uint16_t reg_addr, uint32_t reg_data)
{
	uint8_t cnt = 0;
	int32_t status = 0;
	uint8_t tx_buf[AW_TX_BUF_LEN] = { 0 };

	tx_buf[0] = (reg_addr >> OFFSET_BIT_8) & 0xff;
	tx_buf[1] = reg_addr & 0xff;
	tx_buf[2] = (reg_data >> OFFSET_BIT_24) & 0xff;
	tx_buf[3] = (reg_data >> OFFSET_BIT_16) & 0xff;
	tx_buf[4] = (reg_data >> OFFSET_BIT_8) & 0xff;
	tx_buf[5] = reg_data  & 0xff;

	while (cnt < AW93208QNR_I2C_RETRIES) {
		status = i2c_write_seq(tx_buf, AW_TX_BUF_LEN);
		if (status == AW_OK) {
			return AW_OK;
		} else {
			AWLOGE("error reg_addr:0x%x status= %d, cnt = %d", reg_addr, status, cnt);
			AW_DELAY(1);
			cnt++;
		}
	}

	return -AW_ERR;
}

static int32_t aw93208qnr_i2c_write_bits(uint16_t reg_addr16, uint32_t mask, uint32_t reg_data32)
{
	uint32_t reg_val;

	aw93208qnr_i2c_read(reg_addr16, &reg_val);
	reg_val &= mask;
	reg_val |= (reg_data32 & (~mask));
	aw93208qnr_i2c_write(reg_addr16, reg_val);

	return 0;
}

void aw93208qnr_mode_operation_set(enum AW93208QNR_OPERAION_MODE mode)
{
	if ((mode == AW93208QNR_ACTIVE_MODE) &&
		(old_mode != AW93208QNR_ACTIVE_MODE)) {
		if (old_mode == AW93208QNR_DEEPSLEEP_MODE) {
			aw93208qnr_i2c_write(REG_HOSTCTRL1, REG_HOSTCTRL_EN);
		}
		aw93208qnr_i2c_write(REG_CMD, AW93208QNR_ACTIVE_MODE);
	} else if ((mode == AW93208QNR_SLEEP_MODE) &&
			(old_mode != AW93208QNR_SLEEP_MODE)) {
		if (old_mode == AW93208QNR_DEEPSLEEP_MODE) {
			aw93208qnr_i2c_write(REG_HOSTCTRL1, REG_HOSTCTRL_EN);
		}
		aw93208qnr_i2c_write(REG_CMD, AW93208QNR_SLEEP_MODE);
	} else if ((mode == AW93208QNR_DEEPSLEEP_MODE) &&
			(old_mode != AW93208QNR_DEEPSLEEP_MODE)) {
		aw93208qnr_i2c_write(REG_CMD, AW93208QNR_DEEPSLEEP_MODE);
	} else {
		AWLOGD("failed to operation mode!");
	}
	AW_DELAY(AW_MAX_SCAN_PERRIOD);
	old_mode = mode;
}

enum AW93208QNR_OPERAION_MODE aw93208qnr_mode_operation_get()
{
	uint32_t data = 0;

	aw93208qnr_i2c_read(REG_WST, &data);
	AWLOGD("data = 0x%x", data);
	if (data == AW_GET_REG_ACTIVE_VAL) {
		return AW93208QNR_ACTIVE_MODE;
	} else if (data == AW_GET_REG_SLEEP_VAL) {
		return AW93208QNR_SLEEP_MODE;
	} else if (data == AW_GET_REG_DEEPSLEEP_VAL) {
		return AW93208QNR_DEEPSLEEP_MODE;
	}

	return AW93208QNR_MODE_ERR;
}

// aot: Auto-Offset-Tuning
void aw93208qnr_set_cali(void)
{
	aw93208qnr_i2c_write_bits(REG_SCANCTRL0, AW_SCANCTR_AOTEN_MASK, AW_SCANCTR_AOTEN_EN);
}

void aw93208qnr_diff_get(int32_t *p_diff)
{
	int8_t i = 0;

	for (i = 0; i < AW_CHANNEL_NUM_MAX; i++) {
		aw93208qnr_i2c_read(REG_DIFF_CH0 + (i * AW_REG_STEP), (uint32_t *)(&p_diff[i]));
		p_diff[i] = (int32_t)p_diff[i] >> AW_REMOVE_DECIMAL_BITS;
		AWLOGD("ch:%d diff:%d", i,  p_diff[i]);
	}
}

#if defined(AW_SPP_USED) && defined(AW_OS_USED)
static int32_t aw93208qnr_app_data_unpack(uint8_t *in, uint8_t in_len, aw_app_prf_t *out)
{
	uint32_t valid_dat_len = 0;
	uint64_t sum_r = 0;
	uint64_t sum_v = 0;

	if (in[0] != APK_HEADER) {
		AWLOGD("%s : awinic frame header error.", __func__);
		return AW_ERR;
	}

	if (in[in_len - 2] != APK_END0 || in[in_len - 1] != APK_END1) {
		AWLOGD("%s : awinic frame end error.", __func__);
		return AW_ERR;
	}

	valid_dat_len = ((uint32_t)in[3] << 8) | in[2];
	AWLOGD("%s : aw valid_dat_len = %" PRIu32 ".", __func__, valid_dat_len);

	for (int i = 0; i < valid_dat_len; i++) {
		sum_v += (long)in[i + 4];
	}
	sum_r = (uint64_t)(((uint64_t)in[APK_VALID_DATA_HEADER_V1 + valid_dat_len]) |
			((uint64_t)in[APK_VALID_DATA_HEADER_V1 + valid_dat_len + 1]) << AW_BIT8 |
			((uint64_t)in[APK_VALID_DATA_HEADER_V1 + valid_dat_len + 2]) << AW_BIT16 |
			((uint64_t)in[APK_VALID_DATA_HEADER_V1 + valid_dat_len + 3]) << AW_BIT24 |
			((uint64_t)in[APK_VALID_DATA_HEADER_V1 + valid_dat_len + 4]) << AW_BIT32);
	if (sum_r != sum_v) {
		AWLOGD("%s : aw sum_r = 0x%lld  sum_v = 0x%lld.", __func__, sum_r, sum_v);
		return AW_ERR;
	}
	out->cmd = in[1];
	out->len = valid_dat_len;
	memcpy((void *)out->dat, (void *)&in[APK_VALID_DATA_HEADER_V1], valid_dat_len);

	return AW_OK;
}
static void aw93208qnr_app_data_send(uint8_t cmd, uint8_t *buf, uint32_t length)
{
	uint64_t sum = 0;
	uint8_t send_total_buf[800] = { 0 };

	send_total_buf[0] = APK_HEADER;
	send_total_buf[1] = cmd;
	send_total_buf[2] = (byte)(length & 0xff);
	send_total_buf[3] = (byte)(length >> 8) & 0Xff;

	for (int i = 0; i < length; i++) {
		sum += buf[i];
		send_total_buf[APK_VALID_DATA_HEADER_V1 + i] = buf[i];
	}

	send_total_buf[APK_VALID_DATA_HEADER_V1 + length] = (byte)(sum & AW_ONE_BYTE_1);
	send_total_buf[APK_VALID_DATA_HEADER_V1 + length + 1] = (byte)((sum >> AW_BIT8) & AW_ONE_BYTE_1);
	send_total_buf[APK_VALID_DATA_HEADER_V1 + length + 2] = (byte)((sum >> AW_BIT16) & AW_ONE_BYTE_1);
	send_total_buf[APK_VALID_DATA_HEADER_V1 + length + 3] = (byte)((sum >> AW_BIT24) & AW_ONE_BYTE_1);
	send_total_buf[APK_VALID_DATA_HEADER_V1 + length + 4] = (byte)((sum >> AW_BIT32) & AW_ONE_BYTE_1);
	send_total_buf[APK_VALID_DATA_HEADER_V1 + length + 5] = APK_END0;
	send_total_buf[APK_VALID_DATA_HEADER_V1 + length + 6] = APK_END1;

	length += AW_SPP_PACK_END_LEN_V1;
	g_aw93208qnr_func->spp_func.spp_write(send_total_buf, (uint16_t)length);
}

static void aw93208qnr_app_get_reg(aw_app_prf_t app_data)
{
	uint16_t addr = 0;
	uint8_t sbuf[AW_SPP_REG_MAX_NUM * SAR_REG_DATA_LEN] = { 0 };
	uint8_t addr_arr[2] = { 0 };

	memcpy(&addr, app_data.dat, sizeof(uint16_t));
	if (app_data.dat[2] > AW_SPP_REG_MAX_NUM) {
		app_data.dat[2] = AW_SPP_REG_MAX_NUM;
	}

	addr_arr[0] = (addr >> OFFSET_BIT_8) & 0xff;
	addr_arr[1] = addr & 0xff;
	AWLOGD(" app_data.dat = %d, addr = 0x%x", app_data.dat[2], addr);
	i2c_read_seq(addr_arr, 2, sbuf, app_data.dat[2] * SAR_REG_DATA_LEN);
	for (int32_t i = 0; i < app_data.dat[2]; i++) {
		uint8_t tmp = sbuf[(i * SAR_REG_DATA_LEN) + 3];
		uint8_t tmp1 = sbuf[(i * SAR_REG_DATA_LEN) + 2];
		sbuf[(i * SAR_REG_DATA_LEN) + 3] = sbuf[(i * SAR_REG_DATA_LEN)];
		sbuf[(i * SAR_REG_DATA_LEN) + 2] = sbuf[(i * SAR_REG_DATA_LEN) + 1];
		sbuf[(i * SAR_REG_DATA_LEN) + 1] = tmp1;
		sbuf[(i * SAR_REG_DATA_LEN)] = tmp;
	}

	aw93208qnr_app_data_send(AW_APP_CMD_READ_REG, sbuf, app_data.dat[2] * SAR_REG_DATA_LEN);
}

static void aw93208qnr_app_set_reg(aw_app_prf_t app_data)
{
	uint16_t addr = 0;
	uint32_t data = 0;
	uint8_t sbuf = 0;

	memcpy(&addr, app_data.dat, sizeof(uint16_t));
	memcpy(&data, &app_data.dat[2], sizeof(uint32_t));
	AWLOGD("awinic addr = 0x%x, data = 0x%x", addr, data);
	aw93208qnr_i2c_write(addr, data);

	aw93208qnr_app_data_send(AW_APP_CMD_WRITE_REG, &sbuf, sizeof(uint8_t));
}

static void aw93208qnr_app_send_dev_info(void)
{
	uint8_t buf[6];

	buf[0] = AW_CHIP_CAP;
	buf[1] = AW_SAR_REG_LEN;
	buf[2] = AW_SAR_DATA_LEN;
	buf[3] = AW_COMM_CYCLE;
	buf[4] = PACKS_IN_ONE_COMM;
	buf[5] = AW_CURVE_DATA_LEN;
	aw93208qnr_app_data_send(AW_APP_CMD_GET_DEVICE_INFO, buf, sizeof(buf));
}

static void aw93208qnr_diff_to_air_send(AW_S32 *diff_max, AW_S32 *diff_min)
{
#ifdef AW_SPP_USED
	for (AW_U8 i = 0; i < AW_CHANNEL_NUM_MAX; i++) {
		g_air_send_buf[i * sizeof(AW_S32) + 0] = (uint8_t)diff_max[i];
		g_air_send_buf[i * sizeof(AW_S32) + 1] = (uint8_t)(diff_max[i] >> AW_BIT8);
		g_air_send_buf[i * sizeof(AW_S32) + 2] = (uint8_t)(diff_max[i] >> AW_BIT16);
		g_air_send_buf[i * sizeof(AW_S32) + 3] = (uint8_t)(diff_max[i] >> AW_BIT24);
	}
	for (AW_U8 i = 0; i < AW_CHANNEL_NUM_MAX; i++) {
		g_air_send_buf[sizeof(AW_S32) * AW_CHANNEL_NUM_MAX + i * sizeof(AW_S32) + 0] =
			(uint8_t)diff_min[i];
		g_air_send_buf[sizeof(AW_S32) * AW_CHANNEL_NUM_MAX + i * sizeof(AW_S32) + 1] =
			(uint8_t)(diff_min[i] >> AW_BIT8);
		g_air_send_buf[sizeof(AW_S32) * AW_CHANNEL_NUM_MAX + i * sizeof(AW_S32) + 2] =
			(uint8_t)(diff_min[i] >> AW_BIT16);
		g_air_send_buf[sizeof(AW_S32) * AW_CHANNEL_NUM_MAX + i * sizeof(AW_S32) + 3] =
			(uint8_t)(diff_min[i] >> AW_BIT24);
	}
#endif
}


static void aw93208qnr_data_pack_v1(AW_U8 cmd, AW_U8 *in, AW_U16 in_len, AW_U8 *out, AW_U16 *out_len)
{
	AW_U64 sum = 0;

	out[0] = APK_HEADER;
	out[1] = cmd;
	out[2] = (AW_U8)(in_len & 0xff);
	out[3] = (AW_U8)(in_len >> 8) & 0Xff;

	for (AW_U16 i = 0; i < in_len; i++) {
		sum += in[i];
		out[APK_VALID_DATA_HEADER_V1 + i] = in[i];
	}

	out[APK_VALID_DATA_HEADER_V1 + in_len] = (uint8_t)(sum & AW_ONE_BYTE_1);
	out[APK_VALID_DATA_HEADER_V1 + in_len + 1] = (uint8_t)((sum >> AW_BIT8) & AW_ONE_BYTE_1);
	out[APK_VALID_DATA_HEADER_V1 + in_len + 2] = (uint8_t)((sum >> AW_BIT16) & AW_ONE_BYTE_1);
	out[APK_VALID_DATA_HEADER_V1 + in_len + 3] = (uint8_t)((sum >> AW_BIT24) & AW_ONE_BYTE_1);
	out[APK_VALID_DATA_HEADER_V1 + in_len + 4] = (uint8_t)((sum >> AW_BIT32) & AW_ONE_BYTE_1);
	out[APK_VALID_DATA_HEADER_V1 + in_len + 5] = APK_END0;
	out[APK_VALID_DATA_HEADER_V1 + in_len + 6] = APK_END1;

	*out_len = in_len + AW93208QNR_REDUNDANCY_DATA_LEN_V1;

}

static void aw93208qnr_app_data_send_v1(AW_U8 cmd, AW_U8 *buf, AW_U32 length)
{
	AW_U16 send_len = 0;
	AW_U8 send_total_buf[800] = { 0 };
	//AW_U16 i = 0;

	aw93208qnr_data_pack_v1(cmd, buf, length, send_total_buf, &send_len);

	//for(i=0;i<send_len;i++)
	//	printf("aw93208qnr_app_data_send_v1-----send_total_buf[%d]=0x%x\n",i,(AW_U8)send_total_buf[i]);
	g_aw93208qnr_func->spp_func.spp_write(send_total_buf, (AW_U16)(send_len));
}

/**
 * @brief this func sample diff data for 5s without press and peak to peak value.
 *
 */
void aw93208qnr_diff_to_air(void)
{
	AW_U32 sample_cnt = 500;
	AW_S32 diff[AW_CHANNEL_NUM_MAX];
	AW_S32 diff_max[AW_CHANNEL_NUM_MAX];
	AW_S32 diff_min[AW_CHANNEL_NUM_MAX];
	AW_S32 diff_to_air_vpp[AW_CHANNEL_NUM_MAX];

	memset(diff, 0, sizeof(diff));
	memset(diff_max, 0, sizeof(diff_max));
	memset(diff_min, 0, sizeof(diff_min));
	memset(diff_to_air_vpp, 0, sizeof(diff_to_air_vpp));

	aw93208qnr_diff_get(diff);
	for (int i = 0; i < AW_CHANNEL_NUM_MAX; i++) {
		diff[i] >>= 10;
		diff_max[i] = diff[i];
		diff_min[i] = diff[i];
	}

	while (1) {
		sample_cnt--;
		if (sample_cnt <= 0) {
			break;
		}
		aw93208qnr_diff_get(diff);
		for (int i = 0; i < AW_CHANNEL_NUM_MAX; i++) {
			diff[i] >>= 10;
			if (diff_max[i] < diff[i])
				diff_max[i] = diff[i];
			if (diff_min[i] > diff[i])
				diff_min[i] = diff[i];
		}
		AW_DELAY(10);
	}
	for (int i = 0; i < AW_CHANNEL_NUM_MAX; i++) {
		diff_to_air_vpp[i] = diff_max[i] - diff_min[i];
		AWLOGD("aw93208qnr diff_to_air_vpp[%d] = 0x%x", i, diff_to_air_vpp[i]);
		AWLOGD("aw93208qnr diff_max[%d] = 0x%x", i, diff_max[i]);
		AWLOGD("aw93208qnr diff_min[%d] = 0x%x", i, diff_min[i]);
	}
	aw93208qnr_diff_to_air_send(diff_max, diff_min);
	AWLOGD("leave");
}

void aw93208qnr_offset_cali_send(AW_U32 *offset, AW_U32 *init, AW_U8 offset_state, AW_U8 init_state)
{
#ifdef AW_SPP_USED
	AW_U8 sbuf[2 * sizeof(AW_S32) * AW_CHANNEL_NUM_MAX + 2] = { 0 };

	for (AW_U8 i = 0; i < AW_CHANNEL_NUM_MAX; i++) {
		sbuf[i * sizeof(AW_S32) + 0] = (uint8_t)offset[i];
		sbuf[i * sizeof(AW_S32) + 1] = (uint8_t)(offset[i] >> AW_BIT8);
		sbuf[i * sizeof(AW_S32) + 2] = (uint8_t)(offset[i] >> AW_BIT16);
		sbuf[i * sizeof(AW_S32) + 3] = (uint8_t)(offset[i] >> AW_BIT24);
	}
	for (AW_U8 i = 0; i < AW_CHANNEL_NUM_MAX; i++) {
		sbuf[sizeof(AW_S32) * AW_CHANNEL_NUM_MAX + i * sizeof(AW_S32) + 0] = (uint8_t)init[i];
		sbuf[sizeof(AW_S32) * AW_CHANNEL_NUM_MAX + i * sizeof(AW_S32) + 1] = (uint8_t)(init[i] >> AW_BIT8);
		sbuf[sizeof(AW_S32) * AW_CHANNEL_NUM_MAX + i * sizeof(AW_S32) + 2] = (uint8_t)(init[i] >> AW_BIT16);
		sbuf[sizeof(AW_S32) * AW_CHANNEL_NUM_MAX + i * sizeof(AW_S32) + 3] = (uint8_t)(init[i] >> AW_BIT24);
	}
	sbuf[2 * sizeof(AW_S32) * AW_CHANNEL_NUM_MAX] = offset_state;
	sbuf[2 * sizeof(AW_S32) * AW_CHANNEL_NUM_MAX + 1] = init_state;
	AWLOGD("aw93208qnr_offset_cali_send[%d]",sizeof(sbuf));
	aw93208qnr_app_data_send_v1(AW_APP_CMD_OFFSET_CALI, sbuf, sizeof(sbuf));
#endif
}

/**
 * @brief this func is used for parasitic capacitance calibration.
 *
 */
void aw93208qnr_offset_cali(void)
{
	AW_U8 offset_state = 0;
	AW_U8 init_state = 0;
	AW_U32 cnt = 0;
	AW_U32 reg = 0;
	AW_U32 crange[AW_CHANNEL_NUM_MAX];
	AW_U32 offset[AW_CHANNEL_NUM_MAX];
	AW_S32 initial_data_after_cali[AW_CHANNEL_NUM_MAX];
	AW_U32 reg_afe_cfg1[] = {REG_AFECFG1_CH0, REG_AFECFG1_CH1, REG_AFECFG1_CH2,
		REG_AFECFG1_CH3, REG_AFECFG1_CH4, REG_AFECFG1_CH5,
		REG_AFECFG1_CH6, REG_AFECFG1_CH7,};
	AW_U32 reg_afe_cfg0[] = {REG_AFECFG0_CH0, REG_AFECFG0_CH1, REG_AFECFG0_CH2,
		REG_AFECFG0_CH3, REG_AFECFG0_CH4, REG_AFECFG0_CH5,
		REG_AFECFG0_CH6, REG_AFECFG0_CH7,};
	float cap[AW_CHANNEL_NUM_MAX];
	float aw93208qnr_cap_map[16][2] = { {0, 1.1}, {1, 2.2}, {2, 3.3}, {3, 4.4}, {4, 6.6}, {5, 7.7}, {6, 8.8}, {7, 9.9},
					{8, 11}, {9, 12.1}, {10, 13.2}, {11, 14.3}, {12, 16.5}, {13, 17.6}, {14, 18.7}, {15, 19.8} };

	//step 1: Parasitic capacitance calibration
	aw93208qnr_i2c_write(REG_SCANCTRL0, 0x0000ffff);

	//step 2: Waiting 1s for calibration complete flag
	while (1) {
		if (cnt >= 100) {
			AWLOGD("aw93208qnr get calibration complete flag error");
			break;
		}
		aw93208qnr_i2c_read(REG_STAT0, &reg);
		if (((reg >> AW_BIT16) & 0xff) == 0)
			break;
		cnt++;
		AW_DELAY(10);
	}

	//step 3: Read offset data and restore
	for (AW_U32 i = 0; i < AW_CHANNEL_NUM_MAX; i++) {
		aw93208qnr_i2c_read(reg_afe_cfg1[i], &offset[i]);
		offset[i] &= 0x0000ffff;
		AWLOGD("aw93208qnr reg = 0x%x  data = 0x%x", reg_afe_cfg1[i], offset[i]);
	}

	//step 4: Read the initial data after calibration and restore
	for (AW_U32 i = 0; i < AW_CHANNEL_NUM_MAX; i++) {
		aw93208qnr_i2c_read(REG_INITVAL_CH0 + i * AW_REG_STEP, (AW_U32 *)&initial_data_after_cali[i]);
		AWLOGD("aw93208qnr reg = 0x%x, initial_data_after_cali[%d] = 0x%x", reg_afe_cfg0[i], i, initial_data_after_cali[i]);
	}

	//step 5: Judge whether the offset meets the expectation
	for (AW_U32 i = 0; i < AW_CHANNEL_NUM_MAX; i++) {
		if ((offset[i] > AW93208QNR_OFFSET_MAX) || (offset[i] < AW93208QNR_OFFSET_MIN)) {
			offset_state &= ~(1 << i);
			AWLOGD("offset doesn't meets the expectation, offset[%d] = 0x%x", i, offset[i]);
		} else {
			offset_state |= 1 << i;
			AWLOGD("aw93208qnr offset[%d] = 0x%x", i, offset[i]);
		}
	}

	//step 6: Judge whether the initial data meets the expectation
	for (AW_U32 i = 0; i < AW_CHANNEL_NUM_MAX; i++) {
		aw93208qnr_i2c_read(reg_afe_cfg0[i], &crange[i]);
		crange[i] >>= AW_BIT16;
		crange[i] &= 0x0000000f;
		AWLOGD("aw93208qnr crange[%d] = 0x%2x", i, crange[i]);
		for (AW_U32 j = 0; j < 16; j++) {
			if (crange[i] == aw93208qnr_cap_map[j][0]) {
				cap[i] = aw93208qnr_cap_map[j][1];
				AWLOGD("aw93208qnr cap[%d] = %d / 1000", i, (AW_U32)(cap[i] * 1000));
				break;
			}
		}
	}
	for (AW_U32 i = 0; i < AW_CHANNEL_NUM_MAX; i++) {
		AWLOGD("aw93208qnra initial_data_after_cali[%d] = 0x%x", i, (AW_U32)(initial_data_after_cali[i]));
		AW_S32 result = (AW_S32)((initial_data_after_cali[i] >> 21) * cap[i]);
		if ((result < AW93208QNR_CAP_MIN) || (result > AW93208QNR_CAP_MAX)) {
			init_state &= ~(1 << i);
			AWLOGD("aw93208qnr initial data doesn't meet the expection, result[%d] = (%d / 1000)", i, (AW_U32)(result * 1000));
		} else {
			init_state |= 1 << i;
			AWLOGD("aw93208qnr result[%d] = (%d / 1000)", i, (AW_U32)(result * 1000));
		}
	}
	aw93208qnr_offset_cali_send(offset, (AW_U32 *)initial_data_after_cali, offset_state, init_state);
}

/**
 * @brief this func pack and wirte approach data to flash.
 *
 * @param in data need to write.
 * @param len data len
 */
static AW_U32 aw93208qnr_factory_cali_diff_write(AW_U8 *in, AW_U32 len)
{
	AW_U8 out[DATA_MAX_LEN] = { 0 };
	AW_U16 out_len = 0;

	aw93208qnr_data_pack_v1(AW_APP_CMD_SET_DIFF_TH, in, len, out, &out_len);

	return AW_OK;
}

/**
 * @brief send diff-prox data.
 *
 * @param diff_avg diff avg in prox state
 * @param avg_state diff avg in prox state
 * @param snr_state
 */
static void aw93208qnr_diff_approach_send(AW_S32 *diff_avg, AW_U8 avg_state, AW_U8 snr_state)
{
#ifdef AW_SPP_USED
	for (AW_U8 i = 0; i < AW_CHANNEL_NUM_MAX; i++) {
		g_approach_send_buf[i * sizeof(AW_S32) + 0] = (uint8_t)diff_avg[i];
		g_approach_send_buf[i * sizeof(AW_S32) + 1] = (uint8_t)(diff_avg[i] >> AW_BIT8);
		g_approach_send_buf[i * sizeof(AW_S32) + 2] = (uint8_t)(diff_avg[i] >> AW_BIT16);
		g_approach_send_buf[i * sizeof(AW_S32) + 3] = (uint8_t)(diff_avg[i] >> AW_BIT24);
	}
	g_approach_send_buf[sizeof(AW_S32) * AW_CHANNEL_NUM_MAX] = avg_state;
	g_approach_send_buf[sizeof(AW_S32) * AW_CHANNEL_NUM_MAX + 1] = snr_state;
#endif
}

/**
 * @brief this func sample diff data for 1s with press and calculate average value.
 *
 */
void aw93208qnr_diff_approach(void)
{
	AW_U8 diff_avg_save[AW_CHANNEL_NUM_MAX * sizeof(AW_S32)];
	AW_U32 ret = 0;
	AW_U32 sample_cnt = 100;
	AW_S32 diff[AW_CHANNEL_NUM_MAX];
	AW_S32 diff_avg[AW_CHANNEL_NUM_MAX];
	AW_S64 diff_sum[AW_CHANNEL_NUM_MAX];

	memset(diff_avg_save, 0, sizeof(diff_avg_save));
	memset(diff_avg, 0, sizeof(diff_avg));
	memset(diff_sum, 0, sizeof(diff_sum));
	memset(diff, 0, sizeof(diff));

	while (1) {
		sample_cnt--;
		if (sample_cnt <= 0) {
			sample_cnt = 100;
			break;
		}
		aw93208qnr_diff_get(diff);
		for (int i = 0; i < AW_CHANNEL_NUM_MAX; i++) {
			diff[i] >>= 10;
			diff_sum[i] += diff[i];
		}
		AW_DELAY(10);
	}

	for (AW_U8 i = 0; i < AW_CHANNEL_NUM_MAX; i++) {
		diff_avg[i] = diff_sum[i] / sample_cnt;
		AWLOGD("aw93208qnr diff_avg[%d] = 0x%x", i, diff_avg[i]);
		if (diff_avg[i] < AW93208QNR_DIFF_PROX_MIN || diff_avg[i] > AW93208QNR_DIFF_PROX_MAX)
			AWLOGD("aw93208qnr diff_avg[%d] = 0x%x", i, diff_avg[i]);
		diff_avg_save[i * 4] = (AW_U8)(diff_avg[i] & AW_ONE_BYTE_1);
		diff_avg_save[i * 4 + 1] = (AW_U8)(diff_avg[i] >> AW_BIT8 & AW_ONE_BYTE_1);
		diff_avg_save[i * 4 + 2] = (AW_U8)(diff_avg[i] >> AW_BIT16 & AW_ONE_BYTE_1);
		diff_avg_save[i * 4 + 3] = (AW_U8)(diff_avg[i] >> AW_BIT24 & AW_ONE_BYTE_1);
	}
	ret = aw93208qnr_factory_cali_diff_write(diff_avg_save, sizeof(diff_avg_save));
	if (ret)
		AWLOGD("aw93208qnr data write error");
	aw93208qnr_diff_approach_send(diff_avg, 0, 0);
}

/**
 * @brief this func detect if any channel connected to vdd or gnd.
 *
 *@param gnd_stat Pin short circuited to GND
 *@param vcc_stat Pin short circuited to VCC
 *return If 0, it is normal, otherwise it is abnormal
 */
int32_t aw93208qnr_short_circuit_detect_get_stat(AW_U32 *p_gnd_stat, AW_U32 *p_vcc_stat)
{
	uint32_t gpio_data = 0;
	int32_t ret = AW_OK;

	AWLOGE("aw93208qnr_short_circuit_detect enter");

  	//step1: Enter the sleep state
	aw93208qnr_i2c_write(0x4408, 0x0002);
	aw93208qnr_i2c_write(0xff20, 0x3c00f211);

	//step2: Set gpio mode
	aw93208qnr_i2c_write(0x4904, 0x5555);
  	aw93208qnr_i2c_write(0x4040, 0x0001);

  	//step3: Open input enable
  	aw93208qnr_i2c_write(0x400c, 0x00ff);

 	 //step4:Turn on the pull-up resistor and turn off the pull-down resistor
	aw93208qnr_i2c_write(0x4010, 0x00ff);
	aw93208qnr_i2c_write(0x4014, 0x0000);

	// step5:Read GPIO DATA
	aw93208qnr_i2c_read(0x4008, &gpio_data);
	*p_gnd_stat = gpio_data;
	if (gpio_data != 0x3f) {
		if (gpio_data == 0x3b) {
			AWLOGE(
				"If the cs2 pin is used as the distinguishing slave address pin,"
				"the bit2 is not 1, which will not affect the accuracy of the check");
		} else {
			AWLOGE("vdd abnormal:gpio_data:0x%x", gpio_data);
			ret = -AW_ERR;
		}
	}

	//step6:Turn on the pull-down resistor and turn off the pull-up resistor
	aw93208qnr_i2c_write(0x4010, 0x0000);
	aw93208qnr_i2c_write(0x4014, 0x00ff);

	aw93208qnr_i2c_read(0x4008, &gpio_data);
	*p_vcc_stat = gpio_data;
	if (gpio_data != 0) {
		if (gpio_data == 0x04) {
			AWLOGE(
				"If the cs2 pin is used as the distinguishing slave address pin,"
				"the bit2 is not 0, which will not affect the accuracy of the check");
			} else {
				AWLOGE("vcc abnormal:gpio_data:0x%x", gpio_data);
				ret = -AW_ERR;
			}
		}

	//step7: Enter the active state
	aw93208qnr_i2c_write(0x4904, 0x0);
	aw93208qnr_i2c_write(0x4040, 0x0);
	aw93208qnr_i2c_write(0x400c, 0x0);
	aw93208qnr_i2c_write(0xff20, 0xf011);
	aw93208qnr_i2c_write(0x4408, 0x0001);
	return ret;
}

static void aw93208qnr_short_circuit_state_send(AW_U32 gnd, AW_U32 vcc)
{
#ifdef AW_SPP_USED
	AW_U8 sbuf[8] = {0};

	AWLOGD("short circuit detect gnd=[0x%08X], vcc=[0x%08X]", gnd, vcc);
	sbuf[0] = (uint8_t)gnd;
	sbuf[1] = (uint8_t)(gnd >> AW_BIT8);
	sbuf[2] = (uint8_t)(gnd >> AW_BIT16);
	sbuf[3] = (uint8_t)(gnd >> AW_BIT24);
	sbuf[4] = (uint8_t)vcc;
	sbuf[5] = (uint8_t)(vcc >> AW_BIT8);
	sbuf[6] = (uint8_t)(vcc >> AW_BIT16);
	sbuf[7] = (uint8_t)(vcc >> AW_BIT24);
	aw93208qnr_app_data_send_v1(AW_APP_CMD_SHORT_CIRCUIT, sbuf, sizeof(sbuf));
#endif
}


/**
 * @brief this func detect if any channel connected to vdd or gnd.
 *
 */
static void aw93208qnr_spp_short_circuit_detect(void)
{
	AW_U32 gnd_stat = 0;
	AW_U32 vcc_stat = 0;

	aw93208qnr_short_circuit_detect_get_stat(&gnd_stat, &vcc_stat);
	aw93208qnr_short_circuit_state_send(gnd_stat, vcc_stat);
}

static void aw93208qnr_spp_cmd_handler(uint8_t *dat, uint16_t len)
{
	aw_app_prf_t app_data;

	if (aw93208qnr_app_data_unpack(dat, len, &app_data) != AW_OK) {
		AWLOGD("_app_data_unpack err!");
		return;
	}

	switch (app_data.cmd) {
	case AW_APP_CMD_GET_DEVICE_INFO:
		AWLOGD("awinic get dev info");
		aw93208qnr_app_send_dev_info();
		break;
	case AW_APP_CMD_GET_CURVE_DATA:
		AWLOGD("awinic get curve info");
		g_is_need_irq = AW_FALSE;
		g_aw93208qnr_func->work_thread_func.set_signal(AW93208QNR_SPP_CURVE_RUN);
		break;
	case AW_APP_CMD_READ_REG:
		AWLOGD("awinic get reg");
		aw93208qnr_app_get_reg(app_data);
		break;
	case AW_APP_CMD_WRITE_REG:
		AWLOGD("awinic get curve info");
		aw93208qnr_app_set_reg(app_data);
		break;
	case AW_APP_CMD_GET_ALGO_PARA:
		AWLOGD("awinic get param info");
		break;
	case AW_APP_CMD_SET_ALGO_PARA:
		AWLOGD("awinic set param info");
		break;
	case AW_APP_CMD_OFFSET_CALI:
		AWLOGD("AW_APP_CMD_OFFSET_CALI");
		aw93208qnr_offset_cali();
		break;
	case AW_APP_CMD_DIFF_TO_AIR:
		AWLOGD("AW_APP_CMD_DIFF_TO_AIR");
		aw93208qnr_diff_to_air();
		aw93208qnr_app_data_send_v1(AW_APP_CMD_DIFF_TO_AIR,
				g_air_send_buf, sizeof(g_air_send_buf));
		break;
	case AW_APP_CMD_DIFF_APPROACH:
		AWLOGD("AW_APP_CMD_DIFF_APPROACH");
		aw93208qnr_diff_approach();
		aw93208qnr_app_data_send_v1(AW_APP_CMD_DIFF_APPROACH,
				g_approach_send_buf, sizeof(g_approach_send_buf));
		break;
	case AW_APP_CMD_SHORT_CIRCUIT:
		AWLOGD("AW_APP_CMD_SHORT_CIRCUIT");
		aw93208qnr_spp_short_circuit_detect();
		break;
	case AW_APP_CMD_SET_DIFF_TH:
		AWLOGD("AW_APP_CMD_SET_DIFF_TH");
		aw93208qnr_factory_cali_diff_write(app_data.dat, app_data.len);
		break;
	default:
		AWLOGD("no such commnd.");
		break;
	}
}
#endif

static void aw93208qnr_read_firmware(void)
{
	uint32_t firmware_version = 0;
	int ret = 0;

	ret = aw93208qnr_i2c_read(REG_FIRMWARE, &firmware_version);
	if (ret < 0) {
		AWLOGD("read firmware version err");
		return;
	}
	AWLOGI("firmware version: REG_FIRMWARE :0x%08x!", firmware_version);
}

static int32_t aw93208qnr_read_chipid(void)
{
	int32_t ret = -AW_ERR;
	uint32_t reg_val = 0;

	ret = aw93208qnr_i2c_read(REG_CHIPID, &reg_val);
	if (ret < 0) {
		AWLOGE("read CHIP ID failed: %" PRId32, ret);
		return -AW_ERR;
	}

	switch (reg_val) {
	case AW93208QNR_CHIP_ID:
		AWLOGI("AW93208QNR CHIP ID : 0x%x", reg_val);
		return AW_OK;
	case AW93203CSR_CHIP_ID:
		AWLOGI("AW93203CSR CHIP ID : 0x%x", reg_val);
		break;
	case AW93205DNR_CHIP_ID:
		AWLOGI("AW93205DNR CHIP ID : 0x%x", reg_val);
		break;
	case AW93208CSR_CHIP_ID:
		AWLOGI("AW93208CSR CHIP ID : 0x%x", reg_val);
		break;
	case AW93208_CHIP_ID:
		AWLOGI("AW93208 CHIP ID : 0x%x", reg_val);
		break;

	default:
		AWLOGI("no chipid,need update root and frimware,CHIP ID : 0x%08x", reg_val);
		return -AW_ERR_CHIPID;
	}
	return AW_OK;
}

static int32_t aw93208qnr_recover_fun(void)
{
	int32_t ret = 0;
	uint32_t reg_data = 0;
	uint32_t new_reg_data = 0;

	AWLOGE("enter");
	ret = aw93208qnr_i2c_write(REG_ACCESSEN, REG_OPEN_REG_ACCESS_EN);
	if (ret != AW_OK) {
		AWLOGE("write 0xff20 err");
		return ret;
	}

	ret = aw93208qnr_i2c_read(REG_UPDATA_DIS, &reg_data);
	if (ret != AW_OK) {
		AWLOGE("read REG_UPDATA_DIS err: %" PRId32, ret);
		return ret;
	}

	new_reg_data = reg_data & 0x00ffffff;
	AWLOGE("new_reg_data:0x%08X", new_reg_data);
	ret = aw93208qnr_i2c_write(REG_UPDATA_DIS, new_reg_data);
	if (ret != AW_OK)
		AWLOGE("write REG_UPDATA_DIS err");

	ret = aw93208qnr_i2c_write(REG_ACCESSEN, REG_DEFAULT_ACCESS_EN);
	if (ret != AW_OK) {
		AWLOGE("write 0xff20 err: %" PRId32, ret);
		return -AW_ERR;
	}

	return ret;
}

static int32_t aw93208qnr_soft_reset(void)
{
	int32_t ret = -AW_ERR;

	AWLOGI("enter");
	ret = aw93208qnr_i2c_write(REG_MCFG, REG_SET_MCFG00);
	if (ret != AW_OK) {
		AWLOGD("REG_MCFG err");
		return ret;
	}
	AW_DELAY(REG_MCFG_DELAY_MS);

	ret = aw93208qnr_i2c_write(REG_RSTNALL, REG_RSTNALL_VAL);
	if (ret < 0) {
		AWLOGE("read soft_reset err: %" PRId32, ret);
		return -AW_ERR;
	}

	AW_DELAY(AW_POWER_ON_DELAY_MS);

	return AW_OK;
}

static int32_t aw93208qnr_init_irq_handle(void)
{
	int32_t ret = -AW_ERR;
	uint32_t irq_stat = 0;
	int8_t cnt = AW_INIT_IRQ_DELAY;

	AWLOGD("enter");

	do {
		ret = aw93208qnr_i2c_read(REG_IRQSRC, &irq_stat);
		AWLOGD("REG_IRQSRC-1_irq_stat=0x%x", irq_stat);
		if (ret < 0) {
			AWLOGE("read init irq reg err: %d cnt: %d", ret, cnt);
			return -AW_ERR;
		}
		if (((irq_stat >> REG_IRQSRC_INITOVERIRQ_BIT) & INIT_OVER_IRQ) == INIT_OVER_IRQ_OK) {
			AWLOGD("init over irq ok cnt: %d--irq_stat=0x%x", cnt, irq_stat);
			return AW_OK;
		} else {
			AWLOGE("init over irq no ok cnt: %d-irq_stat=0x%x", cnt, irq_stat);
		}
		AW_DELAY(1);
	} while (cnt--);

	if (cnt < 0) {
		AWLOGE("init over irq err!");
	}

	return -AW_ERR_IRQ_INIT;
}

static int32_t aw93208qnr_en_active(void)
{
	int32_t ret = 0;
	uint32_t reg_data = 0;

	AWLOGD("enter");

	ret = aw93208qnr_i2c_read(REG_ACCESSEN, &reg_data);
	if (ret != AW_OK) {
		AWLOGE("read REG_ACCESSEN err");
		return -AW_ERR;
	}

	ret = aw93208qnr_i2c_write(REG_ACCESSEN, REG_OPEN_REG_ACCESS_EN);
	if (ret != AW_OK) {
		AWLOGE("write REG_ACCESSEN err");
		return -AW_ERR;
	}

	ret = aw93208qnr_i2c_write(AW_REG_GPIOMFP, AW_REG_GPIOMFP_PA00_MFP);
	if (ret != AW_OK) {
		AWLOGE("write AW_REG_GPIOMFP err");
		return -AW_ERR;
	}

	ret = aw93208qnr_i2c_write(REG_ACCESSEN, reg_data);
	if (ret != AW_OK) {
		AWLOGE("write REG_ACCESSEN err");
		return -AW_ERR;
	}

	ret = aw93208qnr_i2c_write(REG_CMD, AW93208QNR_ACTIVE_MODE);
	if (ret != AW_OK) {
		AWLOGE("write REG_CMD err");
		return -AW_ERR;
	} else {
		old_mode = AW93208QNR_ACTIVE_MODE;
		AWLOGD("addr: 0x%x data: 0x%x", REG_CMD, 1);
	}

	ret = aw93208qnr_i2c_write(REG_IRQEN, hostirqen);
	if (ret != AW_OK) {
		AWLOGD("addr: 0x%x data: 0x%x", REG_IRQEN, hostirqen);
		return -AW_ERR;
	} else {
		AWLOGD("addr: 0x%x data: 0x%x", REG_IRQEN, hostirqen);
	}

	return AW_OK;
}


static int32_t aw93208qnr_cap_param_loaded()
{
	return 0;
	int32_t i = 0;
	int32_t ret = 0;
	int32_t len = sizeof(aw_9xx0x_reg_data)/ sizeof(aw_9xx0x_reg_data[0]);

	AWLOGD("start to .c param download!");
	AWLOGD("cap reg buf len = 0x%d", len);

	for (i = 0; i < len; i = i + 2) {
		ret = aw93208qnr_i2c_write((uint16_t)aw_9xx0x_reg_data[i], aw_9xx0x_reg_data[i+1]);
		AWLOGD("reg_addr = 0x%04x, reg_data = 0x%08x",
						aw_9xx0x_reg_data[i],
						aw_9xx0x_reg_data[i+1]);
		if (ret != AW_OK) {
			AWLOGD("i2c write failed");
			return ret;
		}
	}
	AWLOGD(".c param writen completely");
	AWLOGD("cap reg buf len = 0x%d", len);

	return AW_OK;
}

#ifdef WEAR_OPEN_ENABLE
static AW_S32 aw93208qnr_wear_init()
{
	int32_t ret = -1;
	struct aw93208qnr_flash_data flash_data;
	int32_t status = -AW_ERR;

	AWLOGE("enter");
	status = aw93208qnr_flash_read((uint32_t *)&flash_data,
						sizeof(struct aw93208qnr_flash_data));

	aw93208qnr_i2c_write(REG_LEARN_OFFSET_DET_WEAR0, flash_data.flash_wear0[0]);
	aw93208qnr_i2c_write(REG_LEARN_OFFSET_REF_WEAR0, flash_data.flash_wear0[1]);
	aw93208qnr_i2c_write(REG_LEARN_RAW_DATA_DET_WEAR0, flash_data.flash_wear0[2]);
	aw93208qnr_i2c_write(REG_LEARN_RAW_DATA_REF_WEAR0, flash_data.flash_wear0[3]);

	aw93208qnr_i2c_write(REG_LEARN_OFFSET_DET_WEAR1, flash_data.flash_wear1[0]);
	aw93208qnr_i2c_write(REG_LEARN_OFFSET_REF_WEAR1, flash_data.flash_wear1[1]);
	aw93208qnr_i2c_write(REG_LEARN_RAW_DATA_DET_WEAR1, flash_data.flash_wear1[2]);
	aw93208qnr_i2c_write(REG_LEARN_RAW_DATA_REF_WEAR1, flash_data.flash_wear1[3]);

	AWLOGD("%08x, %08x, %08x, %08x, %08x, %08x, %08x, %08x,",
			flash_data.flash_wear0[0], flash_data.flash_wear0[1],
			flash_data.flash_wear0[2], flash_data.flash_wear0[3],
			flash_data.flash_wear1[0], flash_data.flash_wear1[1],
			flash_data.flash_wear1[2], flash_data.flash_wear1[3]);

	return status;
}

static void aw93208qnr_wear0_open_handle()
{
	int32_t ret;
	struct aw93208qnr_flash_data flash_data;
	int32_t status = -AW_ERR;

	AWLOGE("enter");
	status = aw93208qnr_flash_read((uint32_t *)&flash_data,
						sizeof(struct aw93208qnr_flash_data));

	ret = aw93208qnr_i2c_read(REG_LEARN_OFFSET_DET_WEAR0,
							&flash_data.flash_wear0[0]);
	if (ret != AW_OK) {
		AWLOGE("read REG_WEAR_STATE error");
		return;
	}

	ret = aw93208qnr_i2c_read(REG_LEARN_OFFSET_REF_WEAR0,
							&flash_data.flash_wear0[1]);
	if (ret != AW_OK) {
		AWLOGE("read REG_WEAR_STATE error");
		return;
	}

	ret = aw93208qnr_i2c_read(REG_LEARN_RAW_DATA_DET_WEAR0,
							&flash_data.flash_wear0[2]);
	if (ret != AW_OK) {
		AWLOGE("read REG_WEAR_STATE error");
		return;
	}

	ret = aw93208qnr_i2c_read(REG_LEARN_RAW_DATA_REF_WEAR0,
							&flash_data.flash_wear0[3]);
	if (ret != AW_OK) {
		AWLOGE("read REG_WEAR_STATE error");
		return;
	}

	AWLOGE("wear0 %08x %08x %08x %08x", flash_data.flash_wear0[0],
			flash_data.flash_wear0[1], flash_data.flash_wear0[2],
			flash_data.flash_wear0[3]);
	status = aw93208qnr_flash_write((uint32_t *)&flash_data,
						sizeof(struct aw93208qnr_flash_data));
	return;
}

static void aw93208qnr_wear1_open_handle()
{
	int32_t ret;
	struct aw93208qnr_flash_data flash_data;
	int32_t status = -AW_ERR;

	AWLOGE("enter");
	status = aw93208qnr_flash_read((uint32_t *)&flash_data,
						sizeof(struct aw93208qnr_flash_data));

	ret = aw93208qnr_i2c_read(REG_LEARN_OFFSET_DET_WEAR1,
						&flash_data.flash_wear1[0]);
	if (ret != AW_OK) {
		AWLOGE("read REG_WEAR_STATE error");
		return;
	}

	ret = aw93208qnr_i2c_read(REG_LEARN_OFFSET_REF_WEAR1,
							&flash_data.flash_wear1[1]);
	if (ret != AW_OK) {
		AWLOGE("read REG_WEAR_STATE error");
		return;
	}

	ret = aw93208qnr_i2c_read(REG_LEARN_RAW_DATA_DET_WEAR1,
							&flash_data.flash_wear1[2]);
	if (ret != AW_OK) {
		AWLOGE("read REG_WEAR_STATE error");
		return;
	}

	ret = aw93208qnr_i2c_read(REG_LEARN_RAW_DATA_REF_WEAR1,
							&flash_data.flash_wear1[3]);
		if (ret != AW_OK) {
		AWLOGE("read REG_WEAR_STATE error");
		return;
	}

	AWLOGE("wear1 %08x %08x %08x %08x", flash_data.flash_wear1[0],
			flash_data.flash_wear1[1], flash_data.flash_wear1[2],
			flash_data.flash_wear1[3]);

	status = aw93208qnr_flash_write((uint32_t *)&flash_data,
						sizeof(struct aw93208qnr_flash_data));
	return;
}
#endif

static int32_t aw93208qnr_para_loaded()
{
	int32_t i = 0;
	int32_t ret = 0;
	int32_t len = sizeof(aw93208qnr_reg_default) / sizeof(uint32_t);

	AWLOGD("start to download para!");

	for (i = 0; i < len; i = i + 2) {
		if (aw93208qnr_reg_default[i] == REG_IRQEN) {
			hostirqen = aw93208qnr_reg_default[i + 1];
			continue;
		}
		aw93208qnr_i2c_write((uint16_t)aw93208qnr_reg_default[i], aw93208qnr_reg_default[i+1]);
		AWLOGD("reg_addr = 0x%04x, reg_data = 0x%08x",
						aw93208qnr_reg_default[i],
						aw93208qnr_reg_default[i+1]);
	}
	AWLOGD("para writen completely");

	aw_widget_cfg();
	ret = aw93208qnr_cap_param_loaded();
	if (ret != AW_OK) {
		AWLOGD(".c param write failed!");
		return ret;
	}
#ifdef WEAR_OPEN_ENABLE
	aw93208qnr_wear_init();
#endif
	//aw93208qnr_set_cali();
	return aw93208qnr_en_active();
}

static int32_t aw93208qnr_check_sum(const uint8_t *para_data,  uint32_t arr_len)
{
	uint32_t i = 0;
	uint32_t arr_data_sum = 0;
	uint32_t check_sum = AW_GET_32_DATA(para_data[3], para_data[2], para_data[1], para_data[0]);

	AWLOGD("enter");

	for (i = 4; i < arr_len; i++)
		arr_data_sum += para_data[i];

	AWLOGD("check_sum = 0x%x, arr_data_sum = 0x%x arr_len = %d", check_sum, arr_data_sum, arr_len);
	if (check_sum != arr_data_sum) {
		AWLOGD("check_sum != arr_data_sum err");
		return -AW_ERR;
	}

	return AW_OK;
}

/********aw93208qnr_reg_mode_update start********/
static int32_t aw93208qnr_check_isp_go_reg()
{
	int32_t delay_cnt = 100;
	uint32_t r_isp_go_reg = 0;
	int32_t ret = 0;

	do {
		ret = aw93208qnr_i2c_read(REG_ISPGO, &r_isp_go_reg);
		if (ret != AW_OK) {
			AWLOGE("write 0xff20 err");
			return ret;
		}
		if (r_isp_go_reg == 0) {
			break;
		}
		AW_DELAY(1);
	} while (delay_cnt--);

	if (delay_cnt < 0) {
		AWLOGE("check_isp_go_reg err!");
		return -AW_ERR;
	}

	return AW_OK;
}

static int32_t aw93208qnr_close_write_flash_protect(uint32_t flash_addr_flag)
{
	int32_t ret = 0;

	//Open host read / write FMC protection
	ret = aw93208qnr_i2c_write(REG_ACCESSEN, REG_OPEN_APB_ACCESS_EN);
	if (ret != AW_OK) {
		AWLOGE("write 0xff20 err");
		return -AW_ERR;
	}

	//Configure PMC_ CFG register
	ret = aw93208qnr_i2c_write(REG_PMU_CFG, REG_SET_PMU_CFG);
	if (ret != AW_OK) {
		AWLOGE("write 0xff20 err");
		return -AW_ERR;
	}

	//Turn on flash write protection
	if (flash_addr_flag == BOOT_UPDATE) {
		ret = aw93208qnr_i2c_write(REG_ARRAY2_EW_EN, REG_SET_BTROM_EW_EN);
		if (ret != AW_OK) {
			AWLOGE("write 0xff20 err");
			return -AW_ERR;
		}
	}

	return AW_OK;
}

static int32_t aw93208qnr_reg_write_to_flash_once(uint16_t addr, uint32_t w_data)
{
	int32_t ret = 0;

	//Write access address
	ret = aw93208qnr_i2c_write(REG_ISPADR, addr);
	if (ret != AW_OK) {
		AWLOGE("write 0xff20 err");
		return -AW_ERR;
	}

	//Write data
	ret = aw93208qnr_i2c_write(REG_ISPWDATA, w_data);
	if (ret != AW_OK) {
		AWLOGE("write 0xff20 err");
		return -AW_ERR;
	}

	//Configure ISP_CMD reg
	ret = aw93208qnr_i2c_write(REG_ISPCMD, REG_ISP_CMD_CONFIG);
	if (ret != AW_OK) {
		AWLOGE("write 0xff20 err");
		return -AW_ERR;
	}

	//Configure ISP_GO reg
	ret = aw93208qnr_i2c_write(REG_ISPGO, REG_SET_ISP_GO);
	if (ret != AW_OK) {
		AWLOGE("write 0xff20 err");
		return -AW_ERR;
	}

	ret = aw93208qnr_check_isp_go_reg();
	if (ret != AW_OK) {
		AWLOGE("check_isp_go_reg err");
		return -AW_ERR;
	}

	return AW_OK;
}

static uint32_t aw93208qnr_get_bin_checksum(const uint8_t *w_bin_offset,
					uint32_t update_data_len, uint32_t check_len)
{
	uint32_t i = 0;
	uint32_t check_sum = 0;
	uint32_t tmp = 0;
	uint32_t index = 0;

	for (i = 0; i < check_len; i += WORD_LEN) {
		if (i < update_data_len) {
			tmp = AW_GET_32_DATA(w_bin_offset[index + 0],
				w_bin_offset[index + 1],
				w_bin_offset[index + 2],
				w_bin_offset[index + 3]);
			index  += WORD_LEN;
		} else {
			tmp = AW_FLASH_DEFAULT_VAL;
		}
		check_sum += tmp;
	}
	check_sum = ~check_sum + 1;

	return check_sum;
}

static int32_t
aw93208qnr_reg_write_val_to_flash(uint16_t addr, uint32_t val, struct aw_update_common *update_info)
{
	int32_t ret = 0;

	AWLOGD("enter");

	ret = aw93208qnr_close_write_flash_protect(update_info->update_flag);
	if (ret != AW_OK) {
		AWLOGE("close_write_flash_protect err");
		return -AW_ERR;
	}

	ret = aw93208qnr_reg_write_to_flash_once(addr, val);
	if (ret != AW_OK) {
		AWLOGE("write aw93208qnr_reg_write_bin_once err");
		return -AW_ERR;
	}

	//Configure PMU_ CFG register
	ret = aw93208qnr_i2c_write(REG_PMU_CFG, REG_ENSET_PMU_CFG);
	if (ret != AW_OK) {
		AWLOGE("write 0x4820 err");
		return -AW_ERR;
	}

	ret = aw93208qnr_i2c_write(REG_ACCESSEN, REG_DEFAULT_ACCESS_EN);
	if (ret != AW_OK) {
		AWLOGE("write 0xff20 err");
		return ret;
	}

	return AW_OK;
}

static int32_t aw93208qnr_reg_read_val(uint32_t *read_data, uint16_t start_addr)
{
	int32_t ret = 0;
	uint32_t isp_cmd_val;

	//3.config PMU_CFG reg
	ret = aw93208qnr_i2c_write(REG_ISPADR, start_addr);
	if (ret != AW_OK) {
		AWLOGE("config PMU_CFG regerr");
		return -AW_ERR;
	}

	if (start_addr >= 0x4000)
		isp_cmd_val = REG_ISP_CMD_NVR;
	else
		isp_cmd_val = REG_ISP_CMD_MAIN_ARR;
	//4.config ISP_CMD reg
	ret = aw93208qnr_i2c_write(REG_ISPCMD, isp_cmd_val);
	if (ret != AW_OK) {
		AWLOGE("config ISP_CMD reg err");
		return -AW_ERR;
	}
	//5.config ISP_GO reg
	ret = aw93208qnr_i2c_write(REG_ISPGO, REG_SET_ISP_GO);
	if (ret != AW_OK) {
		AWLOGE("config ISP_CMD reg err");
		return -AW_ERR;
	}
	//6.check isp_go reg
	ret = aw93208qnr_check_isp_go_reg();
	if (ret != AW_OK) {
		AWLOGE("config check_isp_go_reg err");
		return -AW_ERR;
	}
	//7 read data
	ret = aw93208qnr_i2c_read(REG_ISPRDATA, read_data);
	if (ret != AW_OK) {
		AWLOGE("config ISP_CMD reg err");
		return -AW_ERR;
	}

	return AW_OK;
}

static int32_t aw93208qnr_rd_or_wi_cmp(struct aw_update_common *update_info,
				const uint8_t *w_bin_offset, uint32_t update_data_len)
{
	int32_t ret = 0;
	uint32_t i = 0;
	uint32_t r_data = 0;
	uint32_t w_data = 0;
	uint32_t read_cnt = update_info->update_data_len;

	AWLOGD("enter");

	//1.config FMC reg
	ret = aw93208qnr_i2c_write(REG_ACCESSEN, REG_OPEN_APB_ACCESS_EN);
	if (ret != AW_OK) {
		AWLOGE("write 0xff20 err");
		return -AW_ERR;
	}
	//2.config PMU_CFG reg
	ret = aw93208qnr_i2c_write(REG_PMU_CFG, REG_ENSET_PMU_CFG);
	if (ret != AW_OK) {
		AWLOGE("config PMU_CFG reg err");
		return -AW_ERR;
	}

	AWLOGE("read_cnt = %d", read_cnt);
	for (i = 0; i < read_cnt; i += WORD_LEN) {
		ret = aw93208qnr_reg_read_val(&r_data,
					update_info->flash_tr_start_addr + i);
		if (ret != AW_OK) {
			AWLOGE("reg_read_bin err");
			return -AW_ERR;
		}
		w_data = AW_GET_32_DATA(w_bin_offset[i + 0],
					w_bin_offset[i + 1],
					w_bin_offset[i + 2],
					w_bin_offset[i + 3]);
//		AWLOGD("i= %d, addr= 0x%08x, W_DATA= 0x%08x, R_DATA= 0x%08x",
//			i, update_info->flash_tr_start_addr + i, w_data, r_data);
		if (w_data != r_data) {
			AWLOGE("w_data != r_data err!");
			AWLOGE("i= %d, addr= 0x%08x, W_DATA= 0x%08x, R_DATA= 0x%08x",
			i, update_info->flash_tr_start_addr + i, w_data, r_data);
			return -AW_ERR;
		}
	}

	ret = aw93208qnr_i2c_write(REG_ACCESSEN, REG_DEFAULT_ACCESS_EN);
	if (ret != AW_OK) {
		AWLOGE("write 0xff20 err");
		return ret;
	}
	AWLOGD("END");

	return AW_OK;
}

static int32_t
aw93208qnr_reg_write_bin_to_flash(struct aw_update_common *update_info)
{
	int32_t ret = 0;
	uint32_t i = 0;
	uint32_t w_data = 0;
	uint32_t index = 0;
	const uint8_t *p_data = update_info->w_bin_offset;
	uint32_t len = update_info->update_data_len;
	uint16_t flash_addr = update_info->flash_tr_start_addr;

	AWLOGD("enter");

	ret = aw93208qnr_close_write_flash_protect(update_info->update_flag);
	if (ret != AW_OK) {
		AWLOGE("close_write_flash_protect err");
		return -AW_ERR;

	}
	for (i = 0; i < len; i += WORD_LEN, index += WORD_LEN) {
		w_data = AW_GET_32_DATA(p_data[index + 0], p_data[index + 1],
				p_data[index + 2], p_data[index + 3]);
		// AWLOGD("w_data :0x%08x", w_data);
		ret = aw93208qnr_reg_write_to_flash_once(flash_addr + i, w_data);
		if (ret != AW_OK) {
			AWLOGD("write aw93208qnr_reg_write_bin_once err");
			return -AW_ERR;
		}
	}

	//Configure PMU_ CFG register
	ret = aw93208qnr_i2c_write(REG_PMU_CFG, REG_ENSET_PMU_CFG);
	if (ret != AW_OK) {
		AWLOGE("write 0x4820 err");
		return -AW_ERR;
	}

	ret = aw93208qnr_i2c_write(REG_ACCESSEN, REG_DEFAULT_ACCESS_EN);
	if (ret != AW_OK) {
		AWLOGE("write 0xff20 err");
		return ret;
	}

	return AW_OK;
}

static int32_t aw93208qnr_erase_sector(struct aw_update_common *update_info)
{
	int32_t ret = 0;
	uint32_t i = 0;
	uint32_t erase_len = update_info->check_info->check_len;
	uint32_t temp = (erase_len % SOCTOR_SIZE > 0) ? 1 : 0;
	uint32_t erase_cnt = erase_len / SOCTOR_SIZE + temp;

	AWLOGD("enter temp = %d erase_cnt = %d", temp, erase_cnt);

	//1.close write protect
	AWLOGD("1.open host write FMC protect");
	ret = aw93208qnr_i2c_write(REG_ACCESSEN, REG_OPEN_APB_ACCESS_EN);
	if (ret != AW_OK) {
		AWLOGE("write 0xff20 err");
		return ret;
	}

	ret = aw93208qnr_i2c_write(REG_PMU_CFG, REG_SET_PMU_CFG);
	if (ret != AW_OK) {
		AWLOGE("write 0xff20 err");
		return ret;
	}

	if (update_info->update_flag == BOOT_UPDATE) {
		ret = aw93208qnr_i2c_write(REG_ARRAY2_EW_EN, REG_SET_BTROM_EW_EN);
		if (ret != AW_OK) {
			AWLOGD("write 0x4794 err");
			return ret;
		}
	}

	for (i = 0; i < erase_cnt; i++)	{
		//2.0x3800~0x3FFF Erase one sector at a time
		ret = aw93208qnr_i2c_write(REG_ISPADR,
				update_info->check_info->flash_check_start_addr + i * SOCTOR_SIZE);
		if (ret != AW_OK) {
			AWLOGE("write 0x4794 err");
			return ret;
		}

		ret = aw93208qnr_i2c_write(REG_ISPCMD, REG_ACCESS_MAIN_ARR);
		if (ret != AW_OK) {
			AWLOGE("write 0x4710 err");
			return ret;
		}

		ret = aw93208qnr_i2c_write(REG_T_RCV, REG_SET_T_RCV);
		if (ret != AW_OK) {
			AWLOGE("write 0x472c err");
			return ret;
		}

		ret = aw93208qnr_i2c_write(REG_ISPGO, REG_SET_ISP_GO);
		if (ret != AW_OK) {
			AWLOGE("write 0x4714 err");
			return ret;
		}

		ret = aw93208qnr_check_isp_go_reg();
		if (ret != AW_OK) {
			AWLOGE("check_isp_go_reg err");
			return ret;
		}
	}
	ret = aw93208qnr_i2c_write(REG_T_RCV, REG_SET_T_RCV_EN);
	if (ret != AW_OK) {
		AWLOGE("write 0x472c err");
		return ret;
	}

	ret = aw93208qnr_i2c_write(REG_PMU_CFG, REG_ENSET_PMU_CFG);
	if (ret != AW_OK) {
		AWLOGE("write 0x4820 err");
		return ret;
	}

	ret = aw93208qnr_i2c_write(REG_ACCESSEN, REG_DEFAULT_ACCESS_EN);
	if (ret != AW_OK) {
		AWLOGE("write 0xff20 err");
		return ret;
	}

	return AW_OK;
}

int32_t aw93208qnr_flash_update(struct aw_update_common *update_info)
{
	int32_t ret = 0;
	uint32_t check_sum = 0;

	AWLOGD("enter read_len = %" PRIu32, update_info->update_data_len);

	//1.open register access enable
	AWLOGE("1.opne register access enable");
	ret = aw93208qnr_i2c_write(REG_ACCESSEN, REG_OPEN_REG_ACCESS_EN);
	if (ret != AW_OK) {
		AWLOGE("write 0xff20 err");
		return ret;
	}
	ret = aw93208qnr_i2c_write(REG_MCFG, REG_OPEN_MCFG_EN);
	if (ret != AW_OK) {
		AWLOGE("0x4444 write 0x10000 err");
		return ret;
	}
	ret = aw93208qnr_i2c_write(REG_PMU_CFG, REG_SET_PMU_CFG);
	if (ret != AW_OK) {
		AWLOGE("0x4820 write 0x6 err");
		return ret;
	}
	if (update_info->update_flag == FRIMWARE_UPDATE) {
		ret = aw93208qnr_i2c_write(REG_ARRAY2_EW_EN, REG_SET_BTROM_EW_EN);
		if (ret != AW_OK) {
			AWLOGE("write 0x4794 err");
			return ret;
		}
	}
	//2.Erase sector (0x3800~0x37ff)
	AWLOGD("2.Erase sector (0x3800~0x37ff)");
	ret = aw93208qnr_erase_sector(update_info);
	if (ret != AW_OK) {
		AWLOGE("erase_sector_main err");
		return ret;
	}

	//3.write boot
	AWLOGD("3.write boot");
	ret = aw93208qnr_reg_write_bin_to_flash(update_info);
	if (ret != AW_OK) {
		AWLOGE("erase_sector_main err");
		return ret;
	}

	//4.read data check
	AWLOGD("4.read data check");
	ret = aw93208qnr_rd_or_wi_cmp(update_info,
				   update_info->w_bin_offset,
				   update_info->update_data_len);
	if (ret != AW_OK) {
		AWLOGE("reg_read_bin err");
		return -AW_ERR;
	}

	//5.write checksum
	AWLOGD("5.write checksum");
	ret = aw93208qnr_reg_write_val_to_flash(update_info->check_info->w_check_en_addr, AW_CHECK_EN_VAL, update_info);
	if (ret != AW_OK) {
		AWLOGE("write checksum en err");
		return -AW_ERR;
	} else {
		AWLOGD("write checksum en ok");
	}

	check_sum = aw93208qnr_get_bin_checksum(update_info->w_bin_offset,
						update_info->update_data_len,
						update_info->check_info->check_len);
	AWLOGD("check_sum = 0x%x", check_sum);
	ret = aw93208qnr_reg_write_val_to_flash(update_info->check_info->w_check_code_addr,
					check_sum, update_info);
	if (ret != AW_OK) {
		AWLOGE("5.write checksum err");
		return -AW_ERR;
	} else {
		AWLOGD("5.write checksum ok");
	}

	//6.open flash protect
	AWLOGD("6.open flash protect");
	if (update_info->update_flag == FRIMWARE_UPDATE) {
		ret = aw93208qnr_i2c_write(REG_ARRAY2_EW_EN, REG_ENSET_BTROM_EW_EN);
		if (ret != AW_OK) {
			AWLOGE("6.open flash protect err");
			return ret;
		}
	}

	AWLOGD("%s update success!!!", ((update_info->update_flag == BOOT_UPDATE)? "bt":"fw"));

	return AW_OK;
}

static int32_t aw93208qnr_bt_version_cmp(int8_t *cmp_val, uint32_t app_version)
{
	uint32_t firmware_version = 0;
	int32_t ret = -AW_ERR;

	AWLOGD("enter");

	ret = aw93208qnr_i2c_read(AW_BT_VER_INF_VERSION, &firmware_version);
	if (ret < 0) {
		AWLOGD("read firmware version err");
		return -AW_ERR;
	}

	AWLOGD("bt REG_FIRMWARE :0x%08x bin_fwver :0x%08x!", firmware_version,
			app_version);

	if (app_version != firmware_version)
		*cmp_val = BIN_VER_UNEQUAL_SOC_VER;
	else
		*cmp_val = BIN_VER_EQUAL_SOC_VER;

	return AW_OK;
}

int32_t aw93208qnr_update_bt_to_flash()
{
	uint32_t arr_len = sizeof(bt_para_data) / sizeof(bt_para_data[0]);
	int32_t ret = 0;
	int8_t cmp_val = 0;
	struct check_info bt_check_info = {
		.check_len = AW_BT_CHECK_LEN,
		.flash_check_start_addr = AW_BT_CHECK_START_ADDR,
		.w_check_en_addr = AW_BT_CHECK_EN_ADDR,
		.w_check_code_addr = AW_BT_CHECK_CODE_ADDR,
	};

	ret = aw93208qnr_check_sum(bt_para_data, arr_len);
	if (ret != AW_OK) {
		AWLOGD("check_um err!");
		return -AW_ERR;
	}

	struct aw_update_common bt_update = {
		.update_flag = BOOT_UPDATE,
		.w_bin_offset = &bt_para_data[72],
		.update_data_len = AW_GET_32_DATA(bt_para_data[71], bt_para_data[70],
											bt_para_data[69], bt_para_data[68]),
		.app_version = AW_GET_32_DATA(bt_para_data[63], bt_para_data[62],
										bt_para_data[61], bt_para_data[60]),
		.flash_tr_start_addr = AW_BT_TR_START_ADDR,
		.check_info = &bt_check_info,
	};

	aw93208qnr_bt_version_cmp(&cmp_val, bt_update.app_version);
	if (cmp_val == BIN_VER_EQUAL_SOC_VER) {
		AWLOGD("The version number of bin fw is equal soc bt, no update!");
		return AW_OK;
	}

	return aw93208qnr_flash_update(&bt_update);
}

int32_t aw93208qnr_update_fw_to_flash()
{
	uint32_t arr_len = sizeof(fw_para_data) / sizeof(fw_para_data[0]);
	int32_t ret = 0;

	ret = aw93208qnr_check_sum(fw_para_data, arr_len);
	if (ret != AW_OK) {
		AWLOGD("check_um err!");
		return -AW_ERR;
	}

	struct check_info fw_check_info = {
		.check_len = AW_FW_CHECK_LEN,
		.flash_check_start_addr = AW_FW_CHECK_START_ADDR,
		.w_check_en_addr = AW_FW_CHECK_EN_ADDR,
		.w_check_code_addr = AW_FW_CHECK_CODE_ADDR,
	};

	struct aw_update_common fw_update = {
		.update_flag = FRIMWARE_UPDATE,
		.w_bin_offset = &fw_para_data[72],
		.update_data_len = AW_GET_32_DATA(fw_para_data[71], fw_para_data[70],
											fw_para_data[69], fw_para_data[68]),
		.app_version = AW_GET_32_DATA(fw_para_data[63], fw_para_data[62],
									fw_para_data[61], fw_para_data[60]),
		.flash_tr_start_addr = AW_FW_TR_START_ADDR,
		.check_info = &fw_check_info,
	};
	AWLOGD("update_data_len = %" PRIu32, fw_update.update_data_len);

	return aw93208qnr_flash_update(&fw_update);
}
/*********************reg mode update boot/frimware end*********************/

/*********************protocol update frimware start****************** *****/

static uint32_t get_pack_checksum(uint8_t *data, uint16_t length, uint8_t module, uint8_t command)
{
	uint32_t i = 0;
	uint32_t check_sum = 0;

	//AWLOGD("enter");

	check_sum = module + command + length;
	for (i = 0; i < length; i += 4) {
		check_sum += AW_GET_32_DATA(data[i + 0], data[i + 1], data[i + 2], data[i + 3]);
		//AWLOGD("aw93208qnr check_sum = 0x%x", check_sum);
	}

	//AWLOGD("aw93208qnr check_sum = 0x%x", check_sum);

	return (~check_sum + 1);
}

static int32_t dri_to_soc_pack_send(uint8_t module, uint8_t command, uint16_t length, uint8_t *data)
{
	int8_t cnt = AW_RETRIES;
	int32_t ret = -1;
	uint32_t checksum = 0;
	uint8_t *prot_pack_w = (uint8_t *)malloc(AW_PACK_FIXED_SIZE + length + SEND_ADDR_LEN);
	if (prot_pack_w == NULL) {
		AWLOGE("malloc err!");
		return -1;
	}

	prot_pack_w[0] = ((uint16_t)PROT_SEND_ADDR & GET_BITS_15_8) >> OFFSET_BIT_8;
	prot_pack_w[1] = (uint16_t)PROT_SEND_ADDR & GET_BITS_7_0;

	//header
	prot_pack_w[2] = ((uint16_t)AW_HEADER_VAL & GET_BITS_15_8) >> OFFSET_BIT_8;
	prot_pack_w[3] = (uint16_t)AW_HEADER_VAL & GET_BITS_7_0;

	//size
	prot_pack_w[4] = ((uint16_t)(AW_PACK_FIXED_SIZE + length) & GET_BITS_15_8) >> OFFSET_BIT_8;
	prot_pack_w[5] = (uint16_t)(AW_PACK_FIXED_SIZE + length) & GET_BITS_7_0;

	//checksum
	checksum = get_pack_checksum(data, length, module, command);
	prot_pack_w[6] = ((uint32_t)checksum & GET_BITS_31_25) >> OFFSET_BIT_24;
	prot_pack_w[7] = ((uint32_t)checksum & GET_BITS_24_16) >> OFFSET_BIT_16;
	prot_pack_w[8] = ((uint32_t)checksum & GET_BITS_15_8) >> OFFSET_BIT_8;
	prot_pack_w[9] = (uint32_t)checksum & GET_BITS_7_0;

	//module
	prot_pack_w[10] = module;

	//command
	prot_pack_w[11] = command;

	//length
	prot_pack_w[12] = ((uint16_t)length & 0xff00) >> OFFSET_BIT_8;
	prot_pack_w[13] = (uint16_t)length & 0x00ff;

	//value
	//AWLOGD("length = %d", length);

	if (length != 0 && data != NULL)
		memcpy(prot_pack_w + AW_PACK_FIXED_SIZE + SEND_ADDR_LEN, data, length);
	else
		AWLOGE("length == 0 or data == NULL");
	/*
	AWLOGD("aw93208qnr addr: 0x%02x 0x%02x", prot_pack_w[0], prot_pack_w[1]);
	for (i = 2; i < AW_PACK_FIXED_SIZE + length + AW_ADDR_SIZE; i += 4) {
		AWLOGD("aw93208qnr prot_pack_w i = %d, 0x%02x 0x%02x 0x%02x 0x%02x",
			i, prot_pack_w[i + 0], prot_pack_w[i + 1],
			prot_pack_w[i + 2], prot_pack_w[i + 3]);
	}
	*/
	do {
		ret = i2c_write_seq(prot_pack_w, AW_PACK_FIXED_SIZE + AW_ADDR_SIZE + length);
		if (ret < 0) {
				AWLOGE("aw93208qnr i2c write cmd err cnt = %d ret = %" PRId32, cnt, ret);
		} else {
			//AWLOGD("aw93208qnr i2c write cmd ok");
			break;
		}
		//usleep_range(2000, 3000);
	} while (cnt--);

	free(prot_pack_w);

	if (cnt < 0) {
		AWLOGD("i2c write cmd err!!! ret = %" PRId32, ret);
		return -AW_ERR;
	}

	return AW_OK;
}

static int32_t soc_to_dri_pack_recv(struct aw_soc_protocol *prot_pack,
							 uint32_t pack_len, uint8_t *addr)
{
	int8_t cnt = AW_RETRIES;
	int32_t ret = -1;

	//AWLOGD("enter");

	if (prot_pack == NULL || pack_len == 0)
		return -1;

	do {
		ret = i2c_read_seq(addr, 2, (uint8_t *)prot_pack, pack_len);
		if (ret < 0)
			AWLOGE("aw93208qnr i2c read cmd err cnt = %d ret = %" PRId32, cnt, ret);
		else
			break;
		//usleep_range(2000, 3000);
	} while (cnt--);

	if (cnt < 0) {
		AWLOGE("aw93208qnr i2c read cmd err!!! ret = %" PRId32, ret);
		return -AW_ERR;
	}

	return AW_OK;
}

/**
 * @brief flash init
 * @param parse pack value
 * @retval err code
 */
static int32_t soc_to_dri_pack_parse(uint32_t length, uint8_t module, uint8_t command)
{
	int32_t ret = -1;
	uint32_t pack_len = AW_PACK_FIXED_SIZE + length;
	uint8_t ack_addr[2] = { 0 };
	uint32_t cmd_status = 0;

	struct aw_soc_protocol *prot_pack_r = (struct aw_soc_protocol *)malloc(pack_len);
	if (prot_pack_r == NULL) {
		AWLOGE("kzalloc_ err!");
		return -1;
	}

	//AWLOGD("enter");

	ack_addr[0] = (uint8_t)(AW_ACK_ADDR >> OFFSET_BIT_8);
	ack_addr[1] = (uint8_t)AW_ACK_ADDR;

	ret = soc_to_dri_pack_recv(prot_pack_r, pack_len, ack_addr);
	if (ret != AW_OK) {
		AWLOGE("pack parse err");
		goto err_pack_parse;
	}

	prot_pack_r->header = AW_REVERSEBYTERS_U16(prot_pack_r->header);
	prot_pack_r->size = AW_REVERSEBYTERS_U16(prot_pack_r->size);
	prot_pack_r->length = AW_REVERSEBYTERS_U16(prot_pack_r->length);
	prot_pack_r->checksum = AW_REVERSEBYTERS_U32(prot_pack_r->checksum);

	cmd_status = AW_GET_32_DATA(prot_pack_r->value[3], prot_pack_r->value[2],
				    prot_pack_r->value[1], prot_pack_r->value[0]);

//	AWLOGD("header= 0x%x, size= 0x%x, length= 0x%x, checksum= 0x%x,",
//			prot_pack_r->header, prot_pack_r->size,
//			prot_pack_r->length, prot_pack_r->checksum);
//	AWLOGD("module= 0x%x, command= 0x%x, length=0x%x, cmd_status = %d",
//			prot_pack_r->module, prot_pack_r->command,
//			prot_pack_r->length, cmd_status);

	if ((module == prot_pack_r->module) && (command == prot_pack_r->command) && (cmd_status == 0)) {
//		AWLOGD("soc_to_dri_pack_parse ok");
	} else {
		AWLOGE("soc_to_dri_pack_parse err!!!");
		return -AW_ERR;
	}

	free(prot_pack_r);

	return AW_OK;

err_pack_parse:
	free(prot_pack_r);
	return -AW_ERR;
}

static int32_t aw93208qnr_fw_version_cmp(int8_t *cmp_val, uint32_t app_version)
{
	uint32_t firmware_version = 0;
	int32_t ret = -AW_ERR;

	AWLOGD("enter");

	ret = aw93208qnr_i2c_read(REG_FIRMWARE, &firmware_version);
	if (ret < 0) {
		AWLOGD("read firmware version err");
		return -AW_ERR;
	}

	AWLOGD("REG_FIRMWARE :0x%08x bin_fwver :0x%08x!", firmware_version, app_version);

	if (app_version != firmware_version)
		*cmp_val = BIN_VER_UNEQUAL_SOC_VER;
	else
		*cmp_val = BIN_VER_EQUAL_SOC_VER;

	return AW_OK;
}

static int32_t aw93208qnr_read_ack_irq()
{
	uint32_t irq_stat = 0;
	int32_t cnt = AW_WAIT_IRQ_CYCLES;
	int32_t ret = 0;

	if (prot_update_fw_flag == SEND_UPDATE_FW_CMD) {
		cnt = AW_PROT_STOP_WAIT_IRQ_CYCLES;
	}

	do {
		AW_DELAY(2);
		ret = aw93208qnr_i2c_read(REG_IRQSRC, &irq_stat);
		AWLOGD("REG_HOSTIRQSRC_2_REG_IRQSRC :0x%x", irq_stat);
		if (ret != AW_OK) {
			AWLOGD("read REG_HOSTIRQSRC err");
			return -AW_ERR;
		}
		if (((irq_stat >> 29) & 0x01) == 1) {
		//	AWLOGD("irq_stat bit29 = 1  cmd send success!");
			break;
		} else {
			//AWLOGE("REG_HOSTIRQSRC val: 0x%x cnt: %d", irq_stat, cnt);
		}
	} while (cnt--);

	if (cnt == -1) {
		AWLOGD("irq_stat != 0 cmd send err!");
		return -AW_ERR;
	}

	return AW_OK;
}

static int32_t aw93208qnr_read_init_comp_irq()
{
	uint32_t irq_stat = 0;
	int32_t cnt = 10;
	int32_t ret = 0;

	do {
		ret = aw93208qnr_i2c_read(REG_IRQSRC, &irq_stat);
		AWLOGD("REG_HOSTIRQSRC-3_REG_IRQSRC :0x%x", irq_stat);
		if (ret != AW_OK) {
			AWLOGD("read REG_HOSTIRQSRC err");
			return -AW_ERR;
		}

		if ((irq_stat >> REG_IRQSRC_INITOVERIRQ_BIT) == INIT_OVER_IRQ_OK) {
//			AWLOGD("stop_flag irq_stat = 1 cmd send success!");
			break;
		} else {
			AWLOGE("REG_HOSTIRQSRC val: 0x%x cnt: %d", irq_stat, cnt);
		}

		AW_DELAY(1);
	} while (cnt--);

	if (cnt == -1) {
		AWLOGD("irq_stat != 0 cmd send err!");
		return -AW_ERR;
	}

	return AW_OK;
}

static int32_t
aw93208qnr_send_once_cmd(uint8_t module, uint8_t command, uint8_t *send_value, uint16_t send_val_len)
{
	int32_t ret = -AW_ERR;
	uint8_t recv_len = 0;
	uint32_t delay_ms_cnt = 0;

	//AWLOGD("enter");

	//1.send cmd
	ret = dri_to_soc_pack_send(module, command, send_val_len, send_value);
	if (ret != AW_OK) {
		AWLOGE("UPDATE_START_CMD err");
		return -AW_ERR;
	}

	ret = aw93208qnr_i2c_write(AW_BT_PROT_CMD_PACK_ADDR, AW_SRAM_FIRST_DETECT);
	if (ret != AW_OK) {
		AWLOGE("REG_CMD_SEND_TIRG err");
		return -AW_ERR;
	}

	//2.send trig
	ret = aw93208qnr_i2c_write(REG_CMD, REG_H2C_TRIG_PARSE_CMD);
	if (ret != AW_OK) {
		AWLOGE("REG_CMD_SEND_TIRG err");
		return -AW_ERR;
	}

	switch (prot_update_fw_flag) {
	case SEND_START_CMD:
		recv_len = SEND_START_CMD_RECV_LEN;
		delay_ms_cnt = SEND_START_CMD_DELAY_MS;
		break;
	case SEND_ERASE_SECTOR_CMD:
		recv_len = SEND_ERASE_CHIP_CMD_RECV_LEN;
		delay_ms_cnt = SEND_ERASE_SECTOR_CMD_DELAY_MS;
		break;
	case SEND_UPDATE_FW_CMD:
		recv_len = SEND_UPDATE_FW_CMD_RECV_LEN;
		delay_ms_cnt = 0;
		break;
	case SEND_UPDATE_CHECK_CODE_CMD:
		recv_len = SEND_UPDATE_CHECK_CODE_CMD_RECV_LEN;
		delay_ms_cnt = SEND_UPDATE_CHECK_CODE_CMD_DELAY_MS;
		break;
	case SEND_RESTORE_CMD:
		recv_len = SEND_RESTORE_CMD_RECV_LEN;
		delay_ms_cnt = SEND_RESTORE_CMD_DELAY_MS;
		break;
	default:
		recv_len = 0;
		delay_ms_cnt = 0;
		break;
	}

//	AWLOGD("delay_ms_cnt = %d", delay_ms_cnt);

	AW_DELAY(delay_ms_cnt);

	//3.Read interrupt information, wait 100ms
	ret = aw93208qnr_read_ack_irq();
	if (ret != AW_OK) {
		AWLOGE("read_ack_irq err");
		return -AW_ERR;
	}

	//4.read start ack and pare pack
	ret = soc_to_dri_pack_parse(recv_len, module, command);
	if (ret != AW_OK) {
		AWLOGE("soc_to_dri_pack_parse err");
		return -AW_ERR;
	}

	return AW_OK;
}

static int32_t aw93208qnr_send_stop_cmd()
{
	int32_t ret = -AW_ERR;

	AWLOGD("enter");
	aw93208qnr_i2c_write(AW_REG_MCFG, AW_CPU_HALT);
	aw93208qnr_i2c_write(AW_REG_ACESS_EN, AW_ACC_PERI);
	aw93208qnr_i2c_write_bits(REG_UPDATA_DIS, AW_REG_UPDATA_DIS_MASK, 0);
	aw93208qnr_i2c_write(REG_ACCESSEN, REG_ACCESSEN_CLOSE);
	aw93208qnr_i2c_write(AW_REG_MCFG, AW_CPU_RUN);

	AW_DELAY(SEND_STOP_CMD_DELAY_MS);

	//Read interrupt information, wait 10ms
	ret = aw93208qnr_read_init_comp_irq();
	if (ret != AW_OK) {
		AWLOGE("stop read_ack_irq err");
		return -AW_ERR;
	}

	return AW_OK;
}

static int32_t
aw93208qnr_reg_read_all_val(uint32_t *read_data, uint32_t read_len, uint8_t flash_addr_flag,
					uint16_t start_addr)
{
	int32_t ret = 0;

	AWLOGD("enter");

	//1.config FMC reg
	ret = aw93208qnr_i2c_write(REG_ACCESSEN, REG_OPEN_APB_ACCESS_EN);
	if (ret != AW_OK) {
		AWLOGE("write 0xff20 err");
		return -AW_ERR;
	}
	//2.config PMU_CFG reg
	ret = aw93208qnr_i2c_write(REG_PMU_CFG, REG_ENSET_PMU_CFG);
	if (ret != AW_OK) {
		AWLOGE("config PMU_CFG reg err");
		return -AW_ERR;
	}

	ret = aw93208qnr_reg_read_val(read_data, start_addr);
	if (ret != AW_OK) {
			AWLOGD("reg_read_bin err");
			return -AW_ERR;
	}
	AWLOGD("addr = 0x%04x read data = 0x%08x", start_addr, *read_data);

	ret = aw93208qnr_i2c_write(REG_ACCESSEN, REG_DEFAULT_ACCESS_EN);
	if (ret != AW_OK) {
		AWLOGE("write 0xff20 err");
		return ret;
	}

	return AW_OK;
}

static int32_t
aw93208qnr_cycle_write_firmware( const uint8_t *fw_data, uint32_t firmware_len, uint32_t flash_addr)
{
	uint8_t value_head_len = TRANSFER_SEQ_LEN + TRANSFER_DTS_ADDR_LEN;
	uint32_t seq = 1;
	int32_t ret = -AW_ERR;
	uint32_t i = 0;
	//uint32_t j = 0;
	uint32_t start_addr = 0;
	uint32_t word_comp_len = 0;
	uint32_t cycle_cnt = 0;
	uint32_t cycle_cnt_last_len = 0;
	//uint32_t send_all_len = 0;
	uint8_t *firmware_info = NULL;
	uint16_t half_cache_len = AW_CACHE_LEN / 4; //max.4058

	AWLOGD("enter half_cache_len = %d", half_cache_len);

	if (firmware_len % WORD_LEN != 0) {
		word_comp_len = WORD_LEN - firmware_len % WORD_LEN;
		AWLOGE("word_comp_len = %d", word_comp_len);
	}

	firmware_len = firmware_len + word_comp_len;
	cycle_cnt = firmware_len / half_cache_len;
	cycle_cnt_last_len = firmware_len % half_cache_len;
	//send_all_len = firmware_len + value_head_len;

	//AWLOGD("firmware_len=%dcycle_cnt=%d last_len =%dall_len=%d",
	//		firmware_len, cycle_cnt, cycle_cnt_last_len, send_all_len);

	for (i = 0; i < cycle_cnt; i++) {
		firmware_info = (uint8_t *)malloc(half_cache_len + value_head_len);
		if (firmware_info == NULL) {
			AWLOGE("devm_kzalloc err");
			return -AW_ERR;
		}

		//Insufficient word makes up for 0xff
		memset(firmware_info, 1, half_cache_len + value_head_len);

		firmware_info[0] = (uint8_t)(seq >> OFFSET_BIT_24);
		firmware_info[1] = (uint8_t)(seq >> OFFSET_BIT_16);
		firmware_info[2] = (uint8_t)(seq >> OFFSET_BIT_8);
		firmware_info[3] = (uint8_t)(seq);

		firmware_info[4] = (uint8_t)(flash_addr >> OFFSET_BIT_24);
		firmware_info[5] = (uint8_t)(flash_addr >> OFFSET_BIT_16);
		firmware_info[6] = (uint8_t)(flash_addr >> OFFSET_BIT_8);
		firmware_info[7] = (uint8_t)(flash_addr);

		//for (j = 0; j < value_head_len; j += 4) {
		//	AWLOGD("cnt = %d tranfer head info 0x%02x 0x%02x 0x%02x 0x%02x",
		//		i, firmware_info[j + 0], firmware_info[j + 1],
		//		firmware_info[j + 2], firmware_info[j + 3]);
		//}

		//AWLOGD("half_cache_len = %d", half_cache_len);
		memcpy(firmware_info + value_head_len,
				&(fw_data[start_addr + (uint64_t)half_cache_len * i]), half_cache_len);

		if (flash_addr + half_cache_len >= AW_NVR_ADDR) {
			AWLOGE("flash addr write err, addr=0x%08X, len=0x%04X",
					flash_addr, half_cache_len);
			goto err_hand;
		}

		ret = aw93208qnr_send_once_cmd(UPDATE_MODULE, UPDATE_TRANSFER_CMD,
					firmware_info, half_cache_len + value_head_len);
		if (ret != AW_OK) {
			AWLOGE("send_transfer_cmd_once err");
			goto err_hand;
		}

		flash_addr += half_cache_len;
		seq++;

		if (firmware_info != NULL) {
			free(firmware_info);
			firmware_info = NULL;
		}
	}

	if (cycle_cnt_last_len != 0) {
		firmware_info = (uint8_t *)malloc(cycle_cnt_last_len + value_head_len);
		if (firmware_info == NULL) {
			AWLOGE("devm_kzalloc err");
			goto err_hand;
		}
		//Insufficient word makes up for 0xff
		memset(firmware_info, 1, cycle_cnt_last_len + value_head_len);

		firmware_info[0] = (uint8_t)(seq >> OFFSET_BIT_24);
		firmware_info[1] = (uint8_t)(seq >> OFFSET_BIT_16);
		firmware_info[2] = (uint8_t)(seq >> OFFSET_BIT_8);
		firmware_info[3] = (uint8_t)(seq);
		firmware_info[4] = (uint8_t)(flash_addr >> OFFSET_BIT_24);
		firmware_info[5] = (uint8_t)(flash_addr >> OFFSET_BIT_16);
		firmware_info[6] = (uint8_t)(flash_addr >> OFFSET_BIT_8);
		firmware_info[7] = (uint8_t)(flash_addr);

	//	for (i = 0; i < value_head_len; i += 4) {
	//		AWLOGD("last_len = %d tranfer head info 0x%02x 0x%02x 0x%02x 0x%02x",
	//			cycle_cnt_last_len, firmware_info[i + 0], firmware_info[i + 1],
	//			firmware_info[i + 2], firmware_info[i + 3]);
	//	}

		memcpy(firmware_info + value_head_len,
				&(fw_data[start_addr + cycle_cnt * (uint64_t)half_cache_len]),
				cycle_cnt_last_len);

		if (flash_addr + cycle_cnt_last_len >= AW_NVR_ADDR) {
			AWLOGE("flash addr write err, addr=0x%08X, len=0x%04X",
					flash_addr, cycle_cnt_last_len);
			goto err_hand;
		}

		ret = aw93208qnr_send_once_cmd(UPDATE_MODULE, UPDATE_TRANSFER_CMD,
					firmware_info, cycle_cnt_last_len + value_head_len);
		if (ret != AW_OK) {
			AWLOGD("send_transfer_cmd_once err");
			goto err_hand;
		}
		if (firmware_info != NULL) {
			free(firmware_info);
			firmware_info = NULL;
		}
	}

	return AW_OK;
err_hand:
	if (firmware_info != NULL) {
		free(firmware_info);
		firmware_info = NULL;
	}
	return -AW_ERR;
}

static int32_t aw93208qnr_write_firmware_checksum(uint8_t *p_checksum)
{
	uint8_t i = 0;
	uint8_t j = 0;
	uint8_t transfer_value_w[AW_EN_TR_CHECK_VALUE_LEN] = { 0 };
	int32_t ret = 0;
	uint32_t r_check_en = 0;
	uint32_t r_checksum = 0;
	uint32_t w_checksum = 0;

	AWLOGD("enter");

	for (i = 0; i < 4; i++) {
		transfer_value_w[i] = (uint8_t)(0 >> ((3 - i) * 8));
	}

	for (i = 4; i < 8; i++) {
		transfer_value_w[i] = (uint8_t)(AW_FW_CHECKSUM_EN_ADDR >> ((3 - j) * 8));
		j++;
	}

	j = 0;
	for (i = 8; i < 12; i++) {
		transfer_value_w[i] = (uint8_t)(AW_CHECK_EN_VAL >> ((3 - j) * 8));
		j++;
	}

	j = 0;
	for (i = 12; i < 16; i++) {
		transfer_value_w[i] = p_checksum[j];
		j++;
	}

	for (i = 0; i < 4; i++) {
		AWLOGD("0x%x 0x%x 0x%x 0x%x",
			transfer_value_w[i * 4 + 0], transfer_value_w[i * 4 + 1],
			transfer_value_w[i * 4 + 2], transfer_value_w[i * 4 + 3]);
	}

	ret = aw93208qnr_send_once_cmd(UPDATE_MODULE, UPDATE_TRANSFER_CMD,
						transfer_value_w, AW_EN_TR_CHECK_VALUE_LEN);
	if (ret != AW_OK) {
		AWLOGD("aw93208qnr_write_firmware_checksum err");
		return -AW_ERR;
	}
	ret = aw93208qnr_reg_read_all_val(&r_check_en, WORD_LEN,
		FLASH_ADDR_BOOT, AW_FW_CHECK_EN_ADDR);
	if (ret != AW_OK) {
		AWLOGD("aw93208qnr_read check_en err");
		return -AW_ERR;
	}
	ret = aw93208qnr_reg_read_all_val(&r_checksum, WORD_LEN,
		FLASH_ADDR_BOOT, AW_FW_CHECK_CODE_ADDR);
	if (ret != AW_OK) {
		AWLOGD("aw93208qnr_read check_en err");
		return -AW_ERR;
	}
	w_checksum = AW_GET_32_DATA(p_checksum[0], p_checksum[1], p_checksum[2], p_checksum[3]);
	AWLOGD("r_check_en :0x%08x, r_checksum 0x%08x", r_check_en, r_checksum);
	if ((r_check_en == AW_CHECK_EN_VAL) && (r_checksum == w_checksum)) {
		AWLOGD("Consistent reading and writing");
		return AW_OK;
	} else {
		AWLOGE("err ! r_check_en != AW_CHECK_EN_VAL || r_checksum != w_checksum");
		return -AW_ERR;
	}
}

static int32_t aw93208qnr_get_fw_and_bt_info(
				const uint8_t *fw_data, uint32_t fw_len,
				uint8_t *p_fw_check_sum)
{
	uint32_t fw_checksum = 0;
	int32_t ret = 0;
	uint32_t bt_version = 0;
	uint32_t bt_date = 0;
	uint32_t bt_checksum = 0;

	ret = aw93208qnr_i2c_read(AW_BT_VER_INF_VERSION, &bt_version);
	if (ret != AW_OK) {
		AWLOGE("read AW_BT_VER_INF_VERSION err");
		return -AW_ERR;
	}

	ret = aw93208qnr_i2c_read(AW_BT_VER_INF_DATE, &bt_date);
	if (ret != AW_OK) {
		AWLOGE("read AW_BT_VER_INF_DATE err");
		return -AW_ERR;
	}

	ret = aw93208qnr_reg_read_all_val(&bt_checksum, WORD_LEN,
				FLASH_ADDR_BOOT, AW_BT_CHECK_SUM_ADDR);
	if (ret != AW_OK) {
		AWLOGE("read bt_checksum err");
		return -AW_ERR;
	}
	AWLOGD("boot version:0x%08x, date:0x%08x, checksum 0x%08x",
			bt_version, bt_date, bt_checksum);

	fw_checksum = aw93208qnr_get_bin_checksum(fw_data, fw_len, AW_FW_CHECK_LEN);
	p_fw_check_sum[0] = (uint8_t)(fw_checksum >> 24);
	p_fw_check_sum[1] = (uint8_t)(fw_checksum >> 16);
	p_fw_check_sum[2] = (uint8_t)(fw_checksum >> 8);
	p_fw_check_sum[3] = (uint8_t)(fw_checksum >> 0);

	AWLOGD("firmwarw checksum 0x%08x", fw_checksum);

	return AW_OK;
}

//erase 63 sector ()
static int32_t aw93208qnr_flash_erase_sector()
{
	uint8_t i = 0;
	uint32_t erase_addr = AW_FLASH_ERASE_SECTOR_START_ADDR;
	uint8_t addr_buf[4] = { 0 };
	int32_t ret = 0;

	for (i = 0; i < AW_ERASE_SECTOR_CNT; i++) {
		addr_buf[0] = (uint8_t)(erase_addr >> OFFSET_BIT_24);
		addr_buf[1] = (uint8_t)(erase_addr >> OFFSET_BIT_16);
		addr_buf[2] = (uint8_t)(erase_addr >> OFFSET_BIT_8);
		addr_buf[3] = (uint8_t)(erase_addr);
		prot_update_fw_flag = SEND_ERASE_SECTOR_CMD;
		ret = aw93208qnr_send_once_cmd(FLASH_MODULE, FLASH_ERASE_SECTOR_CMD,
					addr_buf, sizeof(addr_buf));
		if (ret != AW_OK) {
			AWLOGD("send_UPDATE_START_CMD_cmd err i = %d", i);
			break;
		}
	//	AWLOGD("cnt : %d, addr = 0x%x", i, erase_addr);
		erase_addr += AW_SECTOR_SIZE;
	}

	return ret;
}

static int32_t aw93208qnr_flash_erase_last_sector()
{
	uint32_t erase_addr = AW_FLASH_ERASE_SECTOR_START_ADDR + AW_SECTOR_SIZE * AW_ERASE_SECTOR_CNT;
	uint8_t addr_buf[4] = { 0 };
	int32_t ret = 0;

	addr_buf[0] = (uint8_t)(erase_addr >> OFFSET_BIT_24);
	addr_buf[1] = (uint8_t)(erase_addr >> OFFSET_BIT_16);
	addr_buf[2] = (uint8_t)(erase_addr >> OFFSET_BIT_8);
	addr_buf[3] = (uint8_t)(erase_addr);
	prot_update_fw_flag = SEND_ERASE_SECTOR_CMD;
	ret = aw93208qnr_send_once_cmd(FLASH_MODULE, FLASH_ERASE_SECTOR_CMD,
				addr_buf, sizeof(addr_buf));
	if (ret != AW_OK) {
		AWLOGD("send_UPDATE_START_CMD_cmd");
		return -AW_ERR;
	}
	AWLOGD("cnt : %d, addr = 0x%x", 64, erase_addr);

	return AW_OK;
}

/*
static int32_t aw93208qnr_send_online_cmd()
{
		uint8_t i = 0;
		int32_t ret = 0;
		uint32_t reg_wst_val = 0;

		ret = aw93208qnr_i2c_write(REG_CMD, AW93208QNR_SLEEP_MODE);
		if (ret != AW_OK) {
			AWLOGE("REG_CMD_SEND_TIRG err");
			return -AW_ERR;
        }

		for (i = 0; i < AW_WAIT_ENTER_SLEEP_MODE; i++) {
			ret = aw93208qnr_i2c_read(REG_WST, &reg_wst_val);
			if (ret != AW_OK) {
					AWLOGE("REG_CMD_SEND_TIRG err");
					return -AW_ERR;
			}
			if (reg_wst_val == AW_REG_WST_MODE_SLEEP) {
				AWLOGD("enter SLEEP MODE OK!");
					break;
			}
			AW_DELAY(1);
		}

		if (i == AW_WAIT_ENTER_SLEEP_MODE) {
			AWLOGE("enter SLEEP MODE err");
			return -AW_ERR;
        }

		ret = aw93208qnr_i2c_write(AW_BT_HOST2CPU_TRIG,AW_BT_HOST2CPU_TRIG_ONLINE_UPGRADE_CMD); 
		if (ret != AW_OK) {
			AWLOGD("REG_CMD_SEND_TIRG err");
			return -AW_ERR;
		}

		AW_DELAY(SEND_UPDTAE_CMD_DELAY_MS);

		ret = aw93208qnr_read_ack_irq();
		if (ret != AW_OK) {
			AWLOGE("read_ack_irq err");
			return -AW_ERR;
		}

		return AW_OK;
}*/

static int32_t aw93208qnr_send_online_cmd(void)
{
	int32_t ret = 0;
	int32_t cnt = 200;
	uint32_t irq_stat = 0;

	ret = aw93208qnr_i2c_write(AW_BT_HOST2CPU_TRIG, AW_BT_HOST2CPU_TRIG_ONLINE_UPGRADE_CMD);
	if (ret != AW_OK) {
		AWLOGE("write AW_BT_HOST2CPU_TRIG failed");
		return -AW_ERR;
	}

	AW_DELAY(1);

	do {
		ret = aw93208qnr_i2c_read(REG_IRQSRC, &irq_stat);
		AWLOGE("read irqsrc--4_REG_IRQSRC val: 0x%x", irq_stat);
		if (ret != AW_OK) {
			AWLOGE("read REG_IRQSRC fail");
			return -AW_ERR;
		}
		if (((irq_stat >> 29) & 0x01) == 1) {
			break;
		}
		AW_DELAY(1);
	} while (cnt--);

	if (cnt == -1) {
		AWLOGE("read irqsrc failed!, REG_IRQSRC val: 0x%x", irq_stat);
		return -AW_ERR;
	}

	return AW_OK;
}

static int32_t aw93208qnr_send_all_update_cmd(
					const uint8_t *fw_data,
					uint32_t fw_len,
					uint8_t direct_update_flag)
{
	int8_t update_flag = AW_TRUE;
	int32_t ret = -AW_ERR;
	uint32_t data_tmp = 0;
	uint8_t fw_check_sum[4] = { 0 };
	uint32_t reg_boot_loader_active_val = 0;

	AWLOGD("enter");

	do {
		//1.Send online upgrade command
		AWLOGD("1.Send online upgrade command");
		ret = aw93208qnr_send_online_cmd();
		if (ret != AW_OK) {
			AWLOGD("1.Send online upgrade command err");
			update_flag = AW_FALSE;
			break;
		}

		ret = aw93208qnr_get_fw_and_bt_info(fw_data, fw_len, fw_check_sum);
		if (ret != AW_OK) {
			AWLOGD("aw93208qnr_get_fw_and_bt_infor");
			update_flag = AW_FALSE;
			break;
		}

		//2.send start cmd
		AWLOGD("2.send start cmd");
		prot_update_fw_flag = SEND_START_CMD;
		ret = aw93208qnr_send_once_cmd(UPDATE_MODULE, UPDATE_START_CMD,
				P_AW_START_CMD_SEND_VALUE, AW_START_CMD_SEND_VALUE_LEN);
		if (ret != AW_OK) {
			AWLOGD("send_UPDATE_START_CMD_cmd err");
			update_flag = AW_FALSE;
			break;
		}

		//3.a en fw check erase_last_sector"
		AWLOGD("3.a en fw check erase_last_sector");
		ret = aw93208qnr_flash_erase_last_sector();
		if (ret != AW_OK) {
			AWLOGD("aw93208qnr_flash_erase_sector err");
			update_flag = AW_FALSE;
			break;
		}
		//3.b en fw check
		AWLOGD("3.b en fw check");
		prot_update_fw_flag = SEND_UPDATE_CHECK_CODE_CMD;
		ret = aw93208qnr_write_firmware_checksum(fw_check_sum);
		if (ret != AW_OK) {
			AWLOGD("aw93208qnr_write_firmware_checksum err");
				update_flag = AW_FALSE;
				break;
		}

		//4.send Erase Chip Cmd
		AWLOGD("4.send Erase Chip Cmd");
		ret = aw93208qnr_flash_erase_sector();
		if (ret != AW_OK) {
			AWLOGD("aw93208qnr_flash_erase_sector err");
			update_flag = AW_FALSE;
			break;
		}
		//5.Cycle write firmware
		AWLOGD("5 Cycle write firmware");
		prot_update_fw_flag = SEND_UPDATE_FW_CMD;
		ret = aw93208qnr_cycle_write_firmware(fw_data, fw_len, AW_FLASH_HEAD_ADDR);
		if (ret != AW_OK) {
			AWLOGD("cycle_write_firmware err");
			update_flag = AW_FALSE;
			break;
		}

		//6.send stop
		AWLOGD("6.send stop");
		prot_update_fw_flag = SEND_STOP_CMD;
		ret = aw93208qnr_send_stop_cmd();
		if (ret != AW_OK) {
			AWLOGD("stop err");
			update_flag = AW_FALSE;
			break;
		} else {
			AWLOGD("aw93208qnr_send_all_update_cmd ok, update firmware ok!");
		}
	} while(0);

	if (update_flag == AW_FALSE) {
		AWLOGD("Write through protocol failed, start write through register");

		ret = aw93208qnr_i2c_write(REG_ACCESSEN, REG_ACCESSEN_OPEN);
		if (ret != AW_OK) {
			AWLOGE("REG_APB_ACCESS_EN err");
			return -AW_ERR;
		}

		ret = aw93208qnr_i2c_read(REG_BOOT_LOADER_ACTIVE, &reg_boot_loader_active_val);
		if (ret != AW_OK) {
			AWLOGE("read REG_BOOT_LOADER_ACTIVE err");
			return -AW_ERR;
		}
		if (reg_boot_loader_active_val != 0) {
			ret = aw93208qnr_i2c_write(REG_BOOT_LOADER_ACTIVE, 0);
				if (ret != AW_OK) {
				AWLOGE("write REG_BOOT_LOADER_ACTIVE err");
				return -AW_ERR;
			}
		}

		ret = aw93208qnr_i2c_read(REG_UPDATA_DIS, &data_tmp);
		if (ret != AW_OK) {
			AWLOGE("0x4744 read err");
			return -AW_ERR;
		}
		if (((data_tmp >> 24) & 0xff) != 0) {
			ret = aw93208qnr_i2c_write(REG_UPDATA_DIS, data_tmp & AW_REG_UPDATA_DIS_MASK);
			if (ret != AW_OK) {
				AWLOGE("0x4744 wr err");
				return -AW_ERR;
			}
		}

		ret = aw93208qnr_i2c_write(REG_ACCESSEN, REG_ACCESSEN_CLOSE);
		if (ret != AW_OK) {
			AWLOGE("REG_APB_ACCESS_EN wr err");
			return -AW_ERR;
		}

		if (direct_update_flag == AW_TRUE) {
			AWLOGD("aw93208qnr->direct_updata_flag = AW_TRUE");
			return -AW_ERR;
		}

		return -AW_PROT_UPDATE_ERR;
	}

	AWLOGE("prot update fw ok!!!");

	return AW_OK;
}

static int32_t aw93208qnr_check_chipid(void)
{
	int32_t ret;
	uint32_t chipid;

	AWLOGD("enter");

	ret = aw93208qnr_reg_read_all_val(&chipid, WORD_LEN,
			FLASH_ADDR_BOOT, REG_NVR_CHIPID_ADDR);
	if (ret != AW_OK) {
		AWLOGE("read chipid err");
		return -AW_ERR;
	}

	switch (chipid) {
	case AW93208QNR_CHIP_ID:
		AWLOGD("AW93208QNR NVR CHIP ID : 0x%08X", chipid);
		return AW_OK;
	case AW93203CSR_CHIP_ID:
		AWLOGD("AW93203CSR CHIP ID : 0x%x", chipid);
		break;
	case AW93205DNR_CHIP_ID:
		AWLOGD("AW93205DNR CHIP ID : 0x%x", chipid);
		break;
	case AW93208CSR_CHIP_ID:
		AWLOGD("AW93208CSR CHIP ID : 0x%x", chipid);
		break;
	case AW93208_CHIP_ID:
		AWLOGD("AW93208 CHIP ID : 0x%x", chipid);
		break;
	default:
		AWLOGD("NVR no chipid, CHIP ID : 0x%08x", chipid);
		return -AW_ERR_CHIPID;
	}
  	return AW_OK;
}

int32_t aw93208qnr_fw_update(uint8_t direct_update_flag)
{
	int8_t cmp_val = 0;
	int32_t ret = 0;
	uint32_t arr_len = sizeof(fw_para_data) / sizeof(fw_para_data[0]);

	ret = aw93208qnr_check_sum(fw_para_data, arr_len);
	if (ret != AW_OK) {
		AWLOGD("check_um err!");
		return -AW_ERR;
	}

	struct aw_fw_load_info fw_load_info = {
		.fw_len = AW_GET_32_DATA(fw_para_data[71], fw_para_data[70], fw_para_data[69], fw_para_data[68]),
		.p_fw_data = &fw_para_data[72],
		.app_version = AW_GET_32_DATA(fw_para_data[63], fw_para_data[62], fw_para_data[61], fw_para_data[60]),
		.direct_update_flag = direct_update_flag,
	};

	AWLOGE("fw_len = %d,app_version = 0x%x", fw_load_info.fw_len, fw_load_info.app_version);
	//direct updata_fw
	if (fw_load_info.direct_update_flag == AW_FALSE) {
		aw93208qnr_fw_version_cmp(&cmp_val, fw_load_info.app_version);
		if (cmp_val == BIN_VER_EQUAL_SOC_VER) {
	 		AWLOGD("The version number of bin fw is equal soc fw, no update!");
	 		return AW_OK;
		}
	}

	return aw93208qnr_send_all_update_cmd(fw_load_info.p_fw_data, fw_load_info.fw_len, direct_update_flag);
}

static int32_t aw93208qnr_get_err_info(void)
{
#if 1
	uint32_t err_code = 0;
	uint32_t boot_mode = 0;
	uint32_t jump_info = 0;

	aw93208qnr_i2c_write(REG_ACCESSEN, REG_ACCESSEN_OPEN);

	//Get error check code,(0x09: Firmware verification failed.0x7:boot verification failed)
	aw93208qnr_i2c_read(AW93208QNR_SRAM_ERROR_CODE, &err_code);

	//The bit[31:24] must be 0, otherwise the boot cannot be jumped out actively
	aw93208qnr_i2c_read(REG_UPDATA_DIS, &jump_info);

	//bit8 0:Boot from ROM, 1: Boot from RAM
	aw93208qnr_i2c_read(REG_MCFG, &boot_mode);

	AWLOGE("0x1c00:0x%x, 0x4744:0x%x, 0x4444:0x%x", err_code, jump_info, boot_mode);

	aw93208qnr_i2c_write(REG_ACCESSEN, REG_ACCESSEN_CLOSE);
#endif
	return AW_OK;
}

/*****************aw_protocol_transfer end**************************/
static int32_t aw93208qnr_update_err_handle()
{
	int32_t ret = -1;

	ret = aw93208qnr_update_bt_to_flash();
	if (ret == AW_OK) {
		AWLOGE("update boot to flash ok!!!");
	} else {
		AWLOGE("update_boot_to_flash failed :%" PRId32, ret);
		return -AW_ERR;
	}

	ret = aw93208qnr_update_fw_to_flash();
	if (ret != AW_OK) {
		AWLOGE("update_fw_to_flash failed :%" PRId32, ret);
		return -AW_ERR;
	}

	ret = aw93208qnr_recover_fun();
	if (ret != AW_OK) {
		AWLOGE("recover_fun err");
		return -AW_ERR;
	}

	ret = aw93208qnr_soft_reset();
	if (ret != AW_OK) {
		AWLOGE("soft_reset err");
		return -AW_ERR;
	}
	ret = aw93208qnr_read_chipid();
	if (ret != AW_OK) {
		AWLOGE("read_chipid err");
		return -AW_ERR;
	}

	ret = aw93208qnr_init_irq_handle();
	if (ret != AW_OK) {
		AWLOGE("init_over_irq err");
		return -AW_ERR;
	}

	return AW_OK;
}

// get first position x sldx
int32_t aw93208qnr_get_first_position_x_sldx(uint32_t *first_pos_x, uint32_t sldx)
{
	int32_t ret = 0;
	uint32_t reg_pos_val = 0;

	ret = aw93208qnr_i2c_read((REG_FIRST_POS_SLD0 + REG_SLD_INTERVAL * sldx), &reg_pos_val);

	if (ret < 0) {
		AWLOGE("i2c read error");
		return -AW_ERR;
	}
	*first_pos_x = reg_pos_val & 0xFFFF;

	return AW_OK;
}

// get first position y sldx
int32_t aw93208qnr_get_first_position_y_sldx(uint32_t *first_pos_y, uint32_t sldx)
{
	int32_t ret = 0;
	uint32_t reg_pos_val = 0;

	ret = aw93208qnr_i2c_read((REG_FIRST_POS_SLD0 + REG_SLD_INTERVAL * sldx), &reg_pos_val);

	if (ret < 0) {
		AWLOGE("i2c read error");
		return -AW_ERR;
	}
	*first_pos_y = (reg_pos_val >> 16)  & 0xFFFF;

	return AW_OK;
}

// get now position x sldx
int32_t aw93208qnr_get_now_position_x_sldx(uint32_t *now_pos_x, uint32_t sldx)
{
	int32_t ret = 0;
	uint32_t reg_pos_val = 0;

	ret = aw93208qnr_i2c_read((REG_NOW_POS_SLD0 + REG_SLD_INTERVAL * sldx), &reg_pos_val);

	if (ret < 0) {
		AWLOGE("i2c read error");
		return -AW_ERR;;
	}
	*now_pos_x = reg_pos_val & 0xFFFF;

	return AW_OK;
}

// get now position y sldx
int32_t aw93208qnr_get_now_position_y_sldx(uint32_t *now_pos_y, uint32_t sldx)
{
	int32_t ret = 0;
	uint32_t reg_pos_val = 0;

	ret = aw93208qnr_i2c_read((REG_NOW_POS_SLD0 + REG_SLD_INTERVAL * sldx), &reg_pos_val);

	if (ret < 0) {
		AWLOGE("i2c read error");
		return -AW_ERR;;
	}
	*now_pos_y = (reg_pos_val >> 16)  & 0xFFFF;

	return AW_OK;
}

// get movedistance x sldx
int32_t aw93208qnr_get_movedistance_x_sldx(uint32_t *movedistance_x, uint32_t sldx)
{
	int32_t ret = 0;
	uint32_t reg_pos_val = 0;

	ret = aw93208qnr_i2c_read((REG_MOVE_DISTANCE_SLD0 + REG_SLD_INTERVAL * sldx), &reg_pos_val);

	if (ret < 0) {
		AWLOGE("i2c read error");
		return -AW_ERR;;
	}
	*movedistance_x = reg_pos_val & 0xFFFF;

	return AW_OK;
}

// get movedistance y sldx
int32_t aw93208qnr_get_movedistance_y_sldx(uint32_t *movedistance_y, uint32_t sldx)
{
	int32_t ret = 0;
	uint32_t reg_pos_val = 0;

	ret = aw93208qnr_i2c_read((REG_MOVE_DISTANCE_SLD0 + REG_SLD_INTERVAL * sldx), &reg_pos_val);

	if (ret < 0) {
		AWLOGE("i2c read error");
		return -AW_ERR;;
	}
	*movedistance_y = (reg_pos_val >> 16)  & 0xFFFF;

	return AW_OK;
}

static void aw93208qnr_comb_btn_event_parse(void)
{
	uint32_t btn_event = 0;
	int i = 0, btn0_click_num = 0, btn1_click_num = 0, ret = 0;
	char *event[] = { "REG_SYNC_CLICK_EVENT",
		"REG_SYNC_LONGPRESS_EVENT", "REG_AYNC_CLICK_EVENT",
		"REG_AYNC_LONGPRESS_EVENT", "REG_CLICK_PRESS_EVENT",
		"REG_SYNC_CON_PRESS_EVENT", "REG_AYNC_CON_PRESS_EVENT",
		"REG_BTN0_LONGPRESS_ST", "REG_BTN1_LONGPRESS_ST",};


	ret = aw93208qnr_i2c_read(REG_COMB_BTN_EVENT_ST, &btn_event);
	if (ret != AW_OK) {
		AWLOGE("read REG_COMB_BTN_EVENT_ST error");
		return ;
	}

	for (i = 0; i <= REG_BTN1_LONGPRESS_ST_BIT; i++) {
		if (btn_event & (1 << i))
			AWLOGD("BTN_EVENT: %s", event[i]);
	}
	btn0_click_num = (btn_event >> REG_BTN0_CLICK_NUM_BIT) &
			 AW93208QNR_BTN0_CLICK_NUM_MASK;
	btn1_click_num = (btn_event >> REG_BTN1_CLICK_NUM_BIT) &
			 AW93208QNR_BTN1_CLICK_NUM_MASK;
	if (btn0_click_num)
		AWLOGD("BTN0 click num = %d", btn0_click_num);
	if (btn1_click_num)
		AWLOGD("BTN1 click num = %d", btn1_click_num);
}

static void aw93208qnr_SLDx_parse(uint32_t x, uint32_t reg,
		struct aw93208qnr_irq_status *p_irq_stat_data)
{
	uint32_t btn_event = 0;
	uint32_t prs_event = 0;
	uint32_t sld_event = 0;

	AWLOGD("sld %" PRIu32, x);
	prs_event = (reg >> AW93208QNR_PRESS_STAT_IDX) & AW93208QNR_PRESS_VALID_DAT;
	btn_event = (reg >> AW93208QNR_CLICK_STAT_IDX) & AW93208QNR_CLICK_VALID_DAT;
	sld_event = (reg >> AW93208QNR_SLIDE_STAT_IDX) & AW93208QNR_SLIDE_VALID_DAT;
	p_irq_stat_data->btn_pos_x = (reg >> AW93208QNR_BTN_POS_X_IDX) & AW93208QNR_BTN_POS_MASK;
	p_irq_stat_data->btn_pos_y = (reg >> AW93208QNR_BTN_POS_Y_IDX) & AW93208QNR_BTN_POS_MASK;
	p_irq_stat_data->finger_type = (reg >> AW93208QNR_FINGER_TYPE_RST_IDX) & AW93208QNR_FINGER_TYPE_RST_MASK;

	AWLOGD("prs_event = 0x%" PRIx32, prs_event);
	AWLOGD("btn_event = 0x%" PRIx32, btn_event);
	AWLOGD("sld_event = 0x%" PRIx32, sld_event);

	if (p_irq_stat_data->finger_type)
		AWLOGD("finger_type = %" PRIu32, p_irq_stat_data->finger_type);

	if (p_irq_stat_data->btn_pos_x)
		AWLOGD("btn_pos_x = ch%" PRIu32, p_irq_stat_data->btn_pos_x - 1);
	if (p_irq_stat_data->btn_pos_y)
		AWLOGD("btn_pos_y = ch%" PRIu32, p_irq_stat_data->btn_pos_y - 1);

	if (btn_event) {
		AWLOGD("AW93208QNR_EVENT_CLICK = %" PRIu32, btn_event);
		p_irq_stat_data->click = btn_event;
	}

	switch (prs_event) {
		case AW93208QNR_EVENT_PRESS:
			AWLOGD("AW93208QNR_EVENT_PRESS");
			p_irq_stat_data->press = 1;
			break;
		case AW93208QNR_EVENT_PRESS_LONG:
			AWLOGD("AW93208QNR_EVENT_PRESS_LONG");
			p_irq_stat_data->long_press = 1;
			break;
		case AW93208QNR_EVENT_PRESS_SUPER_LONG:
			AWLOGD("AW93208QNR_EVENT_PRESS_SUPER_LONG");
			p_irq_stat_data->super_long_press = 1;
			break;
		default:
			break;
	}

	switch (sld_event) {
		case AW93208QNR_EVENT_SLIDE_DIR_UP:
			AWLOGD("AW93208QNR_EVENT_SLIDE_DIR_UP");
			p_irq_stat_data->up_wareds = 1;
			break;
		case AW93208QNR_EVENT_SLIDE_DIR_DOWN:
			AWLOGD("AW93208QNR_EVENT_SLIDE_DIR_DOWN");
			p_irq_stat_data->down_wareds = 1;
			break;
		case AW93208QNR_EVENT_SLIDE_DIR_LEFT:
			AWLOGD("AW93208QNR_EVENT_SLIDE_DIR_LEFT");
			p_irq_stat_data->left_wareds = 1;
			break;
		case AW93208QNR_EVENT_SLIDE_DIR_RIGHT:
			AWLOGD("AW93208QNR_EVENT_SLIDE_DIR_RIGHT");
			p_irq_stat_data->right_wareds = 1;
			break;
		default:
			break;
	}
}

static void
aw93208qnr_wear_state_check(struct aw93208qnr_irq_status *p_irq_stat_data)
{
	int32_t ret = 0;
	uint32_t wear_state = 0;

	ret = aw93208qnr_i2c_read(REG_WEAR_STATE, &wear_state);
	if (ret != AW_OK) {
		AWLOGE("read REG_WEAR_STATE error");
		return ;
	}
	p_irq_stat_data->wear = wear_state & WEAR_STATE_MASK;
	AWLOGD("WEAR_EVENT: %s", p_irq_stat_data->wear ? "wear" : "unwear");
}

static void aw93208qnr_prox_status_check(void)
{
	uint32_t curr_stat0 = 0;
	int32_t ret = 0, ch = 0;

	ret = aw93208qnr_i2c_read(REG_STAT0, &curr_stat0);
	if (ret != AW_OK) {
		AWLOGE("i2c IO error");
		return ;
	}

	for (ch = 0; ch < AW_CHANNEL_NUM_MAX * 2; ch++) {
		if ((curr_stat0 & (1 << ch)) != (last_stat0 & (1 << ch)))
			AWLOGD("aw93208qnr %s ch%" PRId32 " %s",
				(ch < AW_CHANNEL_NUM_MAX) ? "prox" : "touch",
				(ch < AW_CHANNEL_NUM_MAX) ? ch :
				ch - AW_CHANNEL_NUM_MAX,
				curr_stat0 & (1 << ch) ? "approch" : "far");
	}
	last_stat0 = curr_stat0;
}

#ifdef LIQUID_DECTET_ENABLE
static void aw93208qnr_liquid_handle()
{
	int32_t ret = 0;
	uint32_t liquid_state = 0;
	uint32_t liquid_height = 0;

	ret = aw93208qnr_i2c_read(REG_LIQUID_HEIGHT_REPORT, &liquid_state);
	if (ret != AW_OK) {
		AWLOGE("read REG_LIQUID_HEIGHT_REPORT error");
		return;
	}
	liquid_height = liquid_state / 1000;
	AWLOGD("liquid_height: %" PRIu32, liquid_height);
}
#endif

static void
aw93208qnr_get_irq_stat(struct aw93208qnr_irq_status *p_irq_stat_data,
			uint32_t *irq_status)
{
	int32_t ret = 0;
	int32_t i = 0;
	uint32_t sld = 0;

	ret = aw93208qnr_i2c_read(REG_IRQSRC, irq_status);
	if (ret != AW_OK) {
		AWLOGE("i2c IO error");
		return ;
	}
	AWLOGD("IRQSRC = 0x%" PRIx32, *irq_status);

	if (*irq_status & ((1 << REG_IRQSRC_PROXANYIRQ_BIT) |
			   (1 << REG_IRQSRC_EXITPROXANYIRQ_BIT) |
			   (1 << REG_IRQSRC_TOUCHANYIRQ_BIT) |
			   (1 << REG_IRQSRC_EXITTOUCHANYIRQ_BIT))) {
		AWLOGD("prox irq");
		aw93208qnr_prox_status_check();
	}
#ifdef LIQUID_DECTET_ENABLE
	if (*irq_status & (i << REG_IRQSRC_LIQUIDIRQ_BIT)) {
		AWLOGD("liquid irq");
		aw93208qnr_liquid_handle();
	}
#else
	if (*irq_status & (1 << REG_IRQSRC_WEARIRQ_BIT)) { //wear
		AWLOGD("wear irq");
		aw93208qnr_wear_state_check(p_irq_stat_data);
	}

	for (i = REG_IRQSRC_SLD0IRQ_BIT; i <= REG_IRQSRC_SLD7IRQ_BIT; i++) {
		if ((*irq_status >> i) & 0x01) {
			ret = aw93208qnr_i2c_read(REG_BAR_REPORT_SLD0 +
				(i - REG_IRQSRC_SLD0IRQ_BIT) * REG_BAR_SLDX_STEP, &sld);
			if (ret != AW_OK) {
				AWLOGE("i2c IO error");
				return ;
			}
			aw93208qnr_SLDx_parse(i - REG_IRQSRC_SLD0IRQ_BIT, sld,
				p_irq_stat_data);
			break;
		}
	}
	aw93208qnr_comb_btn_event_parse();
#endif
#ifdef WEAR_OPEN_ENABLE
	if (*irq_status & (i << REG_IRQSRC_LEARNOVERWEAR0IRQ_BIT)) {
		AWLOGD("wear0 learn irq");
		aw93208qnr_wear0_open_handle();
  	}

	if (*irq_status & (i << REG_IRQSRC_LEARNOVERWEAR1IRQ_BIT)) {
		AWLOGD("wear1 learn irq");
		aw93208qnr_wear1_open_handle();
	}
#endif
	//aw93208qnr_i2c_write(REG_CMD, REG_CMD_SEND_CLEND_CMD);
}

/**
 * @description: callback of irq, don't do any thing here but set signal.
 */
static void aw93208qnr_irq_cb(void)
{
#ifdef AW_OS_USED
	if (g_is_need_irq == AW_TRUE) {
		g_aw93208qnr_func->irq_thread_func.set_signal(AW93208QNR_READ_IRQ_STAT);
	}
#else
	uint32_t p_irq_status = 0;
	struct aw93208qnr_irq_status p_irq_stat_data;
	aw93208qnr_get_irq_stat(&p_irq_stat_data, &p_irq_status);
#endif
}

#ifdef AW_OS_USED
static void aw93208qnr_irq_thread_cb(void)
{
	int32_t ret = 0;
	uint32_t irq_status = 0;
	struct aw93208qnr_irq_status irq_stat_data;

	while (1) {
		ret = 0;
		ret = g_aw93208qnr_func->irq_thread_func.wait_signal_forever();
		memset(&irq_stat_data, 0, sizeof(struct aw93208qnr_irq_status));

		if (ret == AW93208QNR_READ_IRQ_STAT)
			aw93208qnr_get_irq_stat(&irq_stat_data, &irq_status);
	}
}
#endif

// This value is expanded by 10000 times. It needs to be converted to float type
static uint32_t aw93208qnr_self_cap_parasitic_data_get(uint32_t ch, uint32_t reg_data)
{
	uint32_t reg_data_cfg_val = 0;
	uint32_t reg_data_cfg_tmp0 = 0;
	uint32_t reg_data_cfg_tmp1 = 0;

	aw93208qnr_i2c_read(REG_AFECFG1_CH0 + AW_CFG_REG_STEP * ch, &reg_data_cfg_val);
	if (((reg_data >> AW_AFECFG3_CVOFF2X) & 0x1) == 0) {
		reg_data_cfg_tmp0 = (reg_data_cfg_val & 0xff) * AW_FINE_ADJUST_STEP0;
		reg_data_cfg_tmp1 = ((reg_data_cfg_val >> 8) & 0xff) * AW_COARSE_ADJUST_STEP0;
	} else {
		reg_data_cfg_tmp0 = (reg_data_cfg_val & 0xff) * AW_FINE_ADJUST_STEP1;
		reg_data_cfg_tmp1 = ((reg_data_cfg_val >> 8) & 0xff) * AW_COARSE_ADJUST_STEP1;
	}

	return (reg_data_cfg_tmp0 + reg_data_cfg_tmp1);
}

static uint32_t aw_pow2(uint32_t cnt)
{
	uint32_t i = 0;
	uint32_t sum = 1;

	for (i = 0; i < cnt; i++) {
		sum *= 2;
	}

	return sum;
}

static uint32_t aw93208qnr_mul_cap_parasitic_data_get(uint32_t ch, uint32_t reg_data)
{
	uint32_t j = 0;
	uint32_t reg_data_cfg_val = 0;
	uint32_t off_m = 0;
	uint32_t fine_off_f_temp = 0;
	uint32_t off_f = 0;
	uint32_t off_c = 0;
	int32_t s_off_c = 0;

	if (((reg_data >> AW_AFECFG3_CVOFF2X) & 0x1) == 0) {
		aw93208qnr_i2c_read(REG_AFECFG1_CH0 + AW_CFG_REG_STEP * ch, &reg_data_cfg_val);
		off_m = (reg_data_cfg_val >> 16) & 0xff;
		off_f = reg_data_cfg_val & 0xff;
		fine_off_f_temp = off_f * AW_FINE_ADJUST_STEP0;
		off_c = (reg_data_cfg_val >> 8) & 0xff;

		for (j = 0; j < 8; j++) {
			s_off_c += (((1 - 2 * ((off_m >> j) & 0x1)) * ((off_c >> j) & 0x1) * aw_pow2(j)) * AW_COARSE_ADJUST_STEP0);
		}
	} else {
		AWLOGD("ch%" PRIu32 " Mutual tolerance mode does not allow 2x to be configured", ch);
	}

	return AW_ABS((int32_t)fine_off_f_temp + s_off_c);
}

void aw93208qnr_parasitic_cap_get(uint32_t *offset_arr, uint32_t arr_len)
{
	uint32_t i = 0;
	uint32_t reg_data = 0;

	if (offset_arr == NULL) {
		return;
	}

	if (arr_len > AW_CHANNEL_NUM_MAX) {
		arr_len = AW_CHANNEL_NUM_MAX;
	}

	for (i = 0; i < arr_len; i++) {
		aw93208qnr_i2c_read(REG_AFECFG3_CH0 + AW_CFG_REG_STEP * i, &reg_data);
		if (((reg_data >> AW_AFECFG3_CVMULTUALMOD) & 0x1) != 1) {
			//self capacitance
			offset_arr[i] = aw93208qnr_self_cap_parasitic_data_get(i, reg_data);
			AWLOGD("ch:%" PRIu32 ", self capacitance:%" PRIu32 ".%" PRIu32,
				i, offset_arr[i] / 10000, offset_arr[i] % 10000);
		} else if (((reg_data >> AW_AFECFG3_CVMULTUALMOD) & 0x1) != 0) {
			//mutual capacitance
			offset_arr[i] = aw93208qnr_mul_cap_parasitic_data_get(i, reg_data);
			AWLOGD("ch:%" PRIu32 ", mutual capacitance:%" PRIu32 ".%" PRIu32,
				i, offset_arr[i] / 10000, offset_arr[i] % 10000);
		}
	}
}

#if defined(AW_SPP_USED) && defined(AW_OS_USED)

static void aw93208qnr_app_send_curve_dat(void)
{
	uint32_t i = 0;
	uint32_t cnt = 0;
	int32_t spp_offset = 0;
	uint32_t irq_status = 0;
	struct aw93208qnr_irq_status irq_stat_data;
	int32_t raw_data[AW93208QNR_CURVER_LEN] = { 0 };
	int32_t valid[AW93208QNR_CURVER_LEN] = { 0 };
	int32_t baseline[AW93208QNR_CURVER_LEN] = { 0 };
	int32_t diff[AW93208QNR_CURVER_LEN] = { 0 };
	uint32_t now_pos[AW93208QNR_REPORT_POS_DISTANCE_NUMS] = { 0 };
	uint32_t move_distance[AW93208QNR_REPORT_POS_DISTANCE_NUMS] = { 0 };
	uint8_t *buf = malloc(AW_SAR_SPP_ONE_PACK_LEN * PACKS_IN_ONE_COMM);
	uint16_t pos_regs[AW93208QNR_REPORT_POS_DISTANCE_NUMS] = { REG_NOW_POS_SLD0,
							REG_NOW_POS_SLD1, };
	uint16_t distance_regs[AW93208QNR_REPORT_POS_DISTANCE_NUMS] =
			{ REG_MOVE_DISTANCE_SLD0, REG_MOVE_DISTANCE_SLD1 };

	if (buf == NULL) {
		AWLOGE("malloc apply error!");
		return;
	}
	memset(buf, 0, AW_SAR_SPP_ONE_PACK_LEN * PACKS_IN_ONE_COMM);
	AWLOGD("packs size=%d", AW_SAR_SPP_ONE_PACK_LEN * PACKS_IN_ONE_COMM);

	while (AW_TRUE) {
		for (i = 0; i < AW_CHANNEL_NUM_MAX; i++) {
			aw93208qnr_i2c_read(REG_RAW_CH0 + (i * AW_REG_STEP),
					(uint32_t *)&raw_data[i]);
			aw93208qnr_i2c_read(REG_VALID_CH0 + (i * AW_REG_STEP),
					(uint32_t *)&valid[i]);
			aw93208qnr_i2c_read(REG_BASELINE_CH0 + (i * AW_REG_STEP),
					(uint32_t *)&baseline[i]);
			aw93208qnr_i2c_read(REG_DIFF_CH0 + (i * AW_REG_STEP),
					(uint32_t *)&diff[i]);
		}
		for (i = 0; i < AW93208QNR_REPORT_POS_DISTANCE_NUMS; i++) {
			aw93208qnr_i2c_read(pos_regs[i], &now_pos[i]);
			aw93208qnr_i2c_read(distance_regs[i], &move_distance[i]);
		}

		for (i = 0; i < AW93208QNR_CURVER_LEN; i++) {
			spp_offset = i * 4 + cnt * AW_SAR_SPP_ONE_PACK_LEN;
			raw_data[i] >>= 10;
			buf[spp_offset] = (uint8_t)(raw_data[i] & 0xff);
			buf[spp_offset + 1] = (uint8_t)(raw_data[i] >> 8 & 0xff);
			buf[spp_offset + 2] = (uint8_t)(raw_data[i] >> 16 & 0xff);
			buf[spp_offset + 3] = (uint8_t)(raw_data[i] >> 24 & 0xff);
		}

		for (i = 0; i < AW93208QNR_CURVER_LEN; i++) {
			spp_offset = AW_CURVE_DATA_LEN + i * 4 + cnt * AW_SAR_SPP_ONE_PACK_LEN;
			valid[i] >>= 10;
			buf[spp_offset] = (uint8_t)(valid[i] & 0xff);
			buf[spp_offset + 1] = (uint8_t)(valid[i] >> 8 & 0xff);
			buf[spp_offset + 2] = (uint8_t)(valid[i] >> 16 & 0xff);
			buf[spp_offset + 3] = (uint8_t)(valid[i] >> 24 & 0xff);
		}

		for (i = 0; i < AW93208QNR_CURVER_LEN; i++) {
			spp_offset = AW_CURVE_DATA_LEN * 2 + i * 4 + cnt * AW_SAR_SPP_ONE_PACK_LEN;
			baseline[i] >>= 10;
			buf[spp_offset] = (uint8_t)(baseline[i] & 0xff);
			buf[spp_offset + 1] = (uint8_t)(baseline[i] >> 8 & 0xff);
			buf[spp_offset + 2] = (uint8_t)(baseline[i] >> 16 & 0xff);
			buf[spp_offset + 3] = (uint8_t)(baseline[i] >> 24 & 0xff);
		}

		for (uint32_t i = 0; i < AW93208QNR_CURVER_LEN; i++) {
			spp_offset = AW_CURVE_DATA_LEN * 3 + i * 4 + cnt * AW_SAR_SPP_ONE_PACK_LEN;
			diff[i] >>= 10;
			buf[spp_offset] = (uint8_t)(diff[i] & 0xff);
			buf[spp_offset + 1] = (uint8_t)(diff[i] >> 8 & 0xff);
			buf[spp_offset + 2] = (uint8_t)(diff[i] >> 16 & 0xff);
			buf[spp_offset + 3] = (uint8_t)(diff[i] >> 24 & 0xff);
		}

		for (i = 0; i < VIRTUAL_REG_NUM; i++) {
			spp_offset = AW_CURVE_DATA_LEN * 4 + i * 4 + cnt * AW_SAR_SPP_ONE_PACK_LEN;
			//reserve
			buf[spp_offset] = 0x04;
			buf[spp_offset + 1] = 0x03;
			buf[spp_offset + 2] = 0x02;
			buf[spp_offset + 3] = 0x01;
		}

		memset(&irq_stat_data, 0, sizeof(struct aw93208qnr_irq_status));
		aw93208qnr_get_irq_stat(&irq_stat_data, &irq_status);
		spp_offset = AW_CURVE_DATA_LEN * 4 +
			VIRTUAL_REG_BUF_LEN + cnt * AW_SAR_SPP_ONE_PACK_LEN;
		buf[spp_offset + SINGLE_CLICK] = (irq_stat_data.click == 1) ? 1 : 0;
		buf[spp_offset + DOUBLE_CLICK] = (irq_stat_data.click == 2) ? 1 : 0;
		buf[spp_offset + TRIPLE_CLICK] = (irq_stat_data.click == 3) ? 1 : 0;
		buf[spp_offset + LONG_PRESS] = (irq_stat_data.press == 1) ? 1 : 0;
		buf[spp_offset + SUPER_LONG_PRESS] = (irq_stat_data.long_press == 1) ? 1 : 0;
		buf[spp_offset + LEFT_WAREDS] = (irq_stat_data.left_wareds == 1) ? 1 : 0;
		buf[spp_offset + RIGHT_WAREDS] = (irq_stat_data.right_wareds == 1) ? 1 : 0;
		buf[spp_offset + WEAR] = (irq_stat_data.wear == 1) ? 1 : 2;
		buf[spp_offset + UP_WAREDS] = (irq_stat_data.up_wareds == 1) ? 1 : 0;
		buf[spp_offset + DOWN_WAREDS] = (irq_stat_data.down_wareds == 1) ? 1 : 0;
		buf[spp_offset + BTN_POS_X] = irq_stat_data.btn_pos_x;
		buf[spp_offset + BTN_POS_Y] = irq_stat_data.btn_pos_y;

		AWLOGD("buf[%d]=single_click:0x%x", spp_offset + SINGLE_CLICK,
				buf[spp_offset + SINGLE_CLICK]);
		AWLOGD("buf[%d]=double_click:0x%x", spp_offset + DOUBLE_CLICK,
				buf[spp_offset + DOUBLE_CLICK]);
		AWLOGD("buf[%d]=triple_click:0x%x", spp_offset + TRIPLE_CLICK,
				buf[spp_offset + TRIPLE_CLICK]);
		AWLOGD("buf[%d]=long_press:0x%x", spp_offset + LONG_PRESS,
				buf[spp_offset + LONG_PRESS]);
		AWLOGD("buf[%d]=super_perss:0x%x", spp_offset + SUPER_LONG_PRESS,
				buf[spp_offset + SUPER_LONG_PRESS]);
		AWLOGD("buf[%d]=left_wareds:0x%x", spp_offset + LEFT_WAREDS,
				buf[spp_offset + LEFT_WAREDS]);
		AWLOGD("buf[%d]=right_wareds:0x%x", spp_offset + RIGHT_WAREDS,
				buf[spp_offset + RIGHT_WAREDS]);
		AWLOGD("buf[%d]=in_ear:0x%x", spp_offset + WEAR, buf[spp_offset + WEAR]);
		AWLOGD("buf[%d]=up_wareds:0x%x", spp_offset + UP_WAREDS,
				buf[spp_offset + UP_WAREDS]);
		AWLOGD("buf[%d]=down_wareds:0x%x", spp_offset + DOWN_WAREDS,
				buf[spp_offset + DOWN_WAREDS]);
		AWLOGD("buf[%d]=btn_pos_x:0x%x", spp_offset + BTN_POS_X,
				buf[spp_offset + BTN_POS_X]);
		AWLOGD("buf[%d]=btn_pos_y:0x%x", spp_offset + BTN_POS_Y,
				buf[spp_offset + BTN_POS_Y]);

		spp_offset = AW_CURVE_DATA_LEN * 4 + VIRTUAL_REG_BUF_LEN +
			cnt * AW_SAR_SPP_ONE_PACK_LEN + AW_SAR_STATUS_LEN;
		for (i = 0; i < AW93208QNR_REPORT_POS_DISTANCE_NUMS; i ++) {
			*(uint32_t *)(buf + spp_offset + i * SAR_REG_DATA_LEN * 2) = now_pos[i];
			AWLOGD("pos = 0x%08X, x = 0x%04X, y = 0x%04X",
				now_pos[i], now_pos[i] & 0xFF,
				now_pos[i] >> OFFSET_BIT_16);

			*(uint32_t *)(buf + spp_offset + i * SAR_REG_DATA_LEN * 2 + 4) = move_distance[i];
			AWLOGD("distance = 0x%08X, x = 0x%04X, y = 0x%04X",
				move_distance[i], move_distance[i] & 0xFF,
				move_distance[i] >> OFFSET_BIT_16);
		}

		cnt++;
		if (cnt >= PACKS_IN_ONE_COMM) {
			aw93208qnr_app_data_send(AW_APP_CMD_GET_CURVE_DATA,
					buf, AW_SAR_SPP_ONE_PACK_LEN * PACKS_IN_ONE_COMM);
			cnt = 0;
			break;
		}

		AW_DELAY(AW_COMM_CYCLE / PACKS_IN_ONE_COMM);
	}
	free(buf);
}

static void aw93208qnr_work_thread_cb(void)
{
	int32_t ret = 0;

	while (1) {
		ret = g_aw93208qnr_func->work_thread_func.wait_signal_forever();
		if (ret == AW93208QNR_SPP_CURVE_RUN)
			aw93208qnr_app_send_curve_dat();
		g_is_need_irq = AW_TRUE;
	}
}
#endif
void aw93208qnr_cali_get_offset(AW_U8 aot_flag)
{

	AW_U32 offset[AW_CHANNEL_NUM_MAX];

	AW_U32 reg_afe_cfg1[] = {REG_AFECFG1_CH0, REG_AFECFG1_CH1, REG_AFECFG1_CH2,
		REG_AFECFG1_CH3, REG_AFECFG1_CH4, REG_AFECFG1_CH5,
		REG_AFECFG1_CH6, REG_AFECFG1_CH7,};

	AW_U32 offset_f = 0;
	AW_U32 offset_c = 0;


	//step 2: Waiting 1s for calibration complete flag
	if(aot_flag == 1){
		//step 1: Parasitic capacitance calibration
		aw93208qnr_set_cali();
	}
	AW_DELAY(500);
	//step 3: Read offset data and restore
	for (AW_U8 i = 0; i < AW_CHANNEL_NUM_MAX; i++) {
		aw93208qnr_i2c_read(reg_afe_cfg1[i], (uint32_t *)&offset[i]);
		AWLOGD("aw932qnr reg = 0x%x  data = 0x%x", reg_afe_cfg1[i], offset[i]);

		offset_c = (offset[i] >> AW_BIT8) & 0xff;
		offset_f = (offset[i] ) & 0xff;

		offset_c = offset_c* AW_COARSE_ADJUST_STEP0;
		offset_f = offset_f * AW_FINE_ADJUST_STEP0;

		AWLOGD("unsigned cap ofst ch%u: %u.%u pf\r\n",
					i,
					(offset_c +  offset_f)/ AW93208QNR_STEP_LEN_UNSIGNED_CAP_ENLARGE,
					(offset_c +  offset_f) % AW93208QNR_STEP_LEN_UNSIGNED_CAP_ENLARGE);
	}

}

AW_S32 aw93208qnr_read_diff(AW_S32 *diff)
{
	AW_S8 ret = -1;

	for (AW_U32 i = 0; i < AW_CHANNEL_NUM_MAX; i++) {
		ret = aw93208qnr_i2c_read(REG_DIFF_CH0 + (i * AW_REG_STEP),
				(uint32_t *)(diff + i));
		if (ret != AW_OK) {
			AWLOGE("read reg[0x%04X] diff failed: %d",
					REG_DIFF_CH0 + (i * AW_REG_STEP), ret);
			return ret;
		} else {
#ifndef AW_DEBUG_PRINTF_DATA
			AWLOGD("diff: ch[%d]: %d", i, (*(diff + i) >> 10));
#endif
		}
	}

	return AW_OK;
}

AW_S32 aw93208qnr_read_base(AW_S32 *base)
{
	AW_S8 ret = -1;

	for (AW_U32 i = 0; i < AW_CHANNEL_NUM_MAX; i++) {
		ret = aw93208qnr_i2c_read(REG_BASELINE_CH0 + (i * AW_REG_STEP),
				(uint32_t *)(base + i));
		if (ret != AW_OK) {
			AWLOGE("read reg[0x%04X] diff failed: %d",
					REG_BASELINE_CH0 + (i * AW_REG_STEP), ret);
			return ret;
		} else {
#ifndef AW_DEBUG_PRINTF_DATA
			AWLOGD("base: ch[%d]: %d", i, (*(base + i) >> 10));
#endif
		}
	}

	return AW_OK;
}

AW_S32 aw93208qnr_read_valid(AW_S32 *valid)
{
	AW_S8 ret = -1;

  for (AW_U32 i = 0; i < AW_CHANNEL_NUM_MAX; i++) {
    ret = aw93208qnr_i2c_read(REG_VALID_CH0 + (i * AW_REG_STEP),
                              (uint32_t *)(valid + i));
    if (ret != AW_OK) {
      AWLOGE("read reg[0x%04X] valid failed: %d",
             REG_VALID_CH0 + (i * AW_REG_STEP), ret);
      return ret;
    } else {
#ifndef AW_DEBUG_PRINTF_DATA
      AWLOGD("valid: ch[%d]: %d", i, (*(valid + i) >> 10));
#endif
		}
	}

	return AW_OK;
}

AW_S32 aw93208qnr_read_raw(AW_S32 *raw)
{
	AW_S8 ret = -1;

	for (AW_U32 i = 0; i < AW_CHANNEL_NUM_MAX; i++) {
		ret = aw93208qnr_i2c_read(REG_RAW_CH0 + (i * AW_REG_STEP),
				(uint32_t *)(raw + i));
		if (ret != AW_OK) {
			AWLOGE("read reg[0x%04X] raw failed: %d",
					REG_RAW_CH0 + (i * AW_REG_STEP), ret);
			return ret;
		} else {
#ifndef AW_DEBUG_PRINTF_DATA
			AWLOGD("raw: ch[%d]: %d", i, (*(raw + i) >> 10));
#endif
		}
	}

	return AW_OK;
}

AW_S32 aw93208qnr_read_ch_data(void){

	AW_S8 ret = -1;
	AW_S32 valid[AW_CHANNEL_NUM_MAX];
	AW_S32 raw[AW_CHANNEL_NUM_MAX];
	AW_S32 diff[AW_CHANNEL_NUM_MAX];
	AW_S32 base[AW_CHANNEL_NUM_MAX];

	ret = aw93208qnr_read_diff(diff);
	if(ret != AW_OK){
		AWLOGE("read diff error");
	}

	ret = aw93208qnr_read_base(base);
	if(ret != AW_OK){
		AWLOGE("read base error");
	}

	ret = aw93208qnr_read_valid(valid);
	if(ret != AW_OK){
		AWLOGE("read valid error");
	}

	ret = aw93208qnr_read_raw(raw);
	if(ret != AW_OK){
		AWLOGE("read raw error");
	}
#ifdef AW_DEBUG_PRINTF_DATA
	for(AW_U8 i = 0; i < AW_CHANNEL_NUM_MAX; i++){
		AWLOGD("ch = %d, raw = %d, valid = %d, base = %d, diff = %d", i, raw[i] >> 10, valid[i] >> 10, base[i] >> 10, diff[i] >> 10 );
	}
#endif
	return ret;
}

int32_t aw93208qnr_check_flash(void)
{
	uint32_t arr_len = sizeof(fw_para_data) / sizeof(fw_para_data[0]);
	int32_t ret = 0;

	ret = aw93208qnr_check_sum(fw_para_data, arr_len);
	if (ret != AW_OK) {
		AWLOGD("check_um err!");
		return -AW_ERR;
	}

	struct check_info fw_check_info = {
		.check_len = AW_FW_CHECK_LEN,
		.flash_check_start_addr = AW_FW_CHECK_START_ADDR,
		.w_check_en_addr = AW_FW_CHECK_EN_ADDR,
		.w_check_code_addr = AW_FW_CHECK_CODE_ADDR,
	};

	struct aw_update_common fw_update = {
		.update_flag = FRIMWARE_UPDATE,
		.w_bin_offset = &fw_para_data[72],
		.update_data_len = AW_GET_32_DATA(fw_para_data[71], fw_para_data[70], fw_para_data[69], fw_para_data[68]),
		.flash_tr_start_addr = AW_FW_TR_START_ADDR,
		.check_info = &fw_check_info,
	};
	AWLOGD("update_data_len = %" PRIu32, fw_update.update_data_len);

	AWLOGD("4.read data check");
	ret = aw93208qnr_rd_or_wi_cmp(&fw_update,
				   fw_update.w_bin_offset,
				   fw_update.update_data_len);
	if (ret != AW_OK) {
		AWLOGE("check flash err");
		return -AW_ERR;
	}

	return AW_OK;
}

#ifdef WEAR_OPEN_ENABLE

static void wear_open_read_data() {
	uint32_t valid_min_air_wear0 = 0, valid_min_reg_wear0 = 0,
			learn_valid_list_wear0 = 0, raw_det_wear0 = 0, raw_ref_wear0 = 0;
	uint32_t valid_min_air_wear1 = 0, valid_min_reg_wear1 = 0,
			learn_valid_list_wear1 = 0, raw_det_wear1 = 0, raw_ref_wear1 = 0;

	aw93208qnr_i2c_read(REG_VALID_MIN_AIR_WEAR0, &valid_min_air_wear0);
	aw93208qnr_i2c_read(REG_VALID_MIN_REG_WEAR0, &valid_min_reg_wear0);
	aw93208qnr_i2c_read(REG_LEARN_VALID_LAST_WEAR0, &learn_valid_list_wear0);
	aw93208qnr_i2c_read(REG_RAW_DET_WEAR0, &raw_det_wear0);
	aw93208qnr_i2c_read(REG_RAW_REF_WEAR0, &raw_ref_wear0);

	aw93208qnr_i2c_read(REG_VALID_MIN_AIR_WEAR1, &valid_min_air_wear1);
	aw93208qnr_i2c_read(REG_VALID_MIN_REG_WEAR1, &valid_min_reg_wear1);
	aw93208qnr_i2c_read(REG_LEARN_VALID_LAST_WEAR1, &learn_valid_list_wear1);
	aw93208qnr_i2c_read(REG_RAW_DET_WEAR1, &raw_det_wear1);
	aw93208qnr_i2c_read(REG_RAW_REF_WEAR1, &raw_ref_wear1);

	AWLOGD("valid_min_air_wear0 (0x%x), valid_min_reg_wear0 (0x%x), "
			"learn_valid_list_wear0 (0x%x), raw_det_wear0 (0x%x), raw_ref_wear0 "
			"(0x%x), valid_min_air_wear1 (0x%x), valid_min_reg_wear1 (0x%x), "
			"learn_valid_list_wear1 (0x%x), raw_det_wear1 (0x%x), raw_ref_wear1 "
			"(0x%x)\n",
			valid_min_air_wear0, valid_min_reg_wear0, learn_valid_list_wear0,
			raw_det_wear0, raw_ref_wear0, valid_min_air_wear0, valid_min_reg_wear0,
			learn_valid_list_wear0, raw_det_wear0, raw_ref_wear0);
}

void aw93208qnr_wear_open_cali(uint32_t *mode_cfg_wear0,
                               uint32_t *mode_cfg_wear1) {
	uint32_t modecfg_wear0, modecfg_wear1;
	aw93208qnr_i2c_read(REG_MODECFG_WEAR0, &modecfg_wear0);
	*mode_cfg_wear0 = modecfg_wear0;
	aw93208qnr_i2c_write(REG_MODECFG_WEAR0, modecfg_wear0 & (~0x000f));

	aw93208qnr_i2c_read(REG_MODECFG_WEAR1, &modecfg_wear1);
	*mode_cfg_wear1 = modecfg_wear1;
	aw93208qnr_i2c_write(REG_MODECFG_WEAR1, modecfg_wear1 & (~0x000f));

	aw93208qnr_i2c_write_bits(REG_SCANCTRL0, AW_SCANCTR_AOTEN_MASK,
								AW_SCANCTR_AOTEN_EN);
	AW_DELAY(500);
	aw93208qnr_i2c_write(REG_MODECFG_WEAR0, modecfg_wear0);
	aw93208qnr_i2c_write(REG_MODECFG_WEAR1, modecfg_wear1);
}

void aw93208qnr_wear_auto_learn() {
	aw93208qnr_i2c_write(REG_CMD, AW93208QNR_WEAR_AUTO_LEARN_MODE);
}

AW_S32 aw93208qnr_wear_open_data_init() {
	struct aw93208qnr_flash_data flash_data;
	int32_t status = -AW_ERR;
	uint16_t ret = -1;
	uint32_t wear_ch_wear0 = 0, wear_ch_ref_wear0 = 0, wear_ch_wear1 = 0,
			wear_ch_ref_wear1 = 0;
	uint32_t mode_cfg_wear0 = 0, mode_cfg_wear1 = 0;
	uint16_t offset_det_wear0_addr = 0, offset_ref_wear0_addr = 0,
				raw_data_det_wear0_addr = 0, raw_data_ref_wear0_addr = 0;
	uint16_t offset_det_wear1_addr = 0, offset_ref_wear1_addr = 0,
				raw_data_det_wear1_addr = 0, raw_data_ref_wear1_addr = 0;

	aw93208qnr_wear_open_cali(&mode_cfg_wear0, &mode_cfg_wear1);

	wear_ch_wear0 = (mode_cfg_wear0 & 0x00f0) >> 4;
	wear_ch_ref_wear0 = (mode_cfg_wear0 & 0x0f00) >> 8;

	wear_ch_wear1 = (mode_cfg_wear1 & 0x00f0) >> 4;
	wear_ch_ref_wear1 = (mode_cfg_wear1 & 0x0f00) >> 8;

	AWLOGD("mode_cfg_wear0 = %08x, mode_cfg_wear1= %08x ", mode_cfg_wear0, mode_cfg_wear1);

	AWLOGD("wear_ch_wear0 = %08x, wear_ch_ref_wear0 = %08x wear_ch_wear1= %08x wear_ch_ref_wear1 =%08x",
		wear_ch_wear0, wear_ch_ref_wear0, wear_ch_wear1, wear_ch_ref_wear1);

	offset_det_wear0_addr = REG_OFFSET_DET_WEAR0 + wear_ch_wear0 * REG_WEAR_OPEN_STEP;
	offset_ref_wear0_addr = REG_OFFSET_DET_WEAR0 + wear_ch_ref_wear0 * REG_WEAR_OPEN_STEP;
	raw_data_det_wear0_addr = REG_RAW_DATA_DET_WEAR0 + wear_ch_wear0 * REG_WEAR_OPEN_STEP;
	raw_data_ref_wear0_addr = REG_RAW_DATA_DET_WEAR0 + wear_ch_ref_wear0 * REG_WEAR_OPEN_STEP;

	AWLOGD("offset_det_wear0_addr = %08x, offset_ref_wear0_addr= %08x "
			"raw_data_det_wear0_addr = %08x raw_data_ref_wear0_addr = %08x",
			offset_det_wear0_addr, offset_ref_wear0_addr, raw_data_det_wear0_addr, raw_data_ref_wear0_addr);

	offset_det_wear1_addr = REG_OFFSET_DET_WEAR0 + wear_ch_wear1 * REG_WEAR_OPEN_STEP;
	offset_ref_wear1_addr = REG_OFFSET_DET_WEAR0 + wear_ch_ref_wear1 * REG_WEAR_OPEN_STEP;
	raw_data_det_wear1_addr = REG_RAW_DATA_DET_WEAR0 + wear_ch_wear1 * REG_WEAR_OPEN_STEP;
	raw_data_ref_wear1_addr = REG_RAW_DATA_DET_WEAR0 + wear_ch_ref_wear1 * REG_WEAR_OPEN_STEP;

	AWLOGD("offset_det_wear1_addr = %08x, offset_ref_wear1_addr= %08x "
			"raw_data_det_wear1_addr = %08x raw_data_ref_wear1_addr = %08x",
			offset_det_wear1_addr, offset_ref_wear1_addr, raw_data_det_wear1_addr, raw_data_ref_wear1_addr);

	aw93208qnr_i2c_read(offset_det_wear0_addr, &flash_data.flash_wear0[0]);
	aw93208qnr_i2c_read(offset_ref_wear0_addr, &flash_data.flash_wear0[1]);
	aw93208qnr_i2c_read(raw_data_det_wear0_addr, &flash_data.flash_wear0[2]);
	aw93208qnr_i2c_read(raw_data_ref_wear0_addr, &flash_data.flash_wear0[3]);

	AWLOGD("offset_det_wear0_value = %08x, offset_ref_wear0_value= %08x "
			"raw_data_det_wear0_value = %08x raw_data_ref_wear0_value = %08x",
			flash_data.flash_wear0[0], flash_data.flash_wear0[1],
			flash_data.flash_wear0[2], flash_data.flash_wear0[3]);

	aw93208qnr_i2c_read(offset_det_wear1_addr, &flash_data.flash_wear1[0]);
	aw93208qnr_i2c_read(offset_ref_wear1_addr, &flash_data.flash_wear1[1]);
	aw93208qnr_i2c_read(raw_data_det_wear1_addr, &flash_data.flash_wear1[2]);
	aw93208qnr_i2c_read(raw_data_ref_wear1_addr, &flash_data.flash_wear1[3]);
	AWLOGD("offset_det_wear1_value = %08x, offset_ref_wear1_value= %08x "
			"raw_data_det_wear1_value = %08x raw_data_ref_wear1_value = %08x",
			flash_data.flash_wear1[0], flash_data.flash_wear1[1],
			flash_data.flash_wear1[2], flash_data.flash_wear1[3]);

	aw93208qnr_i2c_write(REG_LEARN_OFFSET_DET_WEAR0, flash_data.flash_wear0[0]);
	aw93208qnr_i2c_write(REG_LEARN_OFFSET_REF_WEAR0, flash_data.flash_wear0[1]);
	aw93208qnr_i2c_write(REG_LEARN_RAW_DATA_DET_WEAR0, flash_data.flash_wear0[2]);
	aw93208qnr_i2c_write(REG_LEARN_RAW_DATA_REF_WEAR0, flash_data.flash_wear0[3]);
	aw93208qnr_i2c_write(REG_LEARN_OFFSET_DET_WEAR1, flash_data.flash_wear1[0]);
	aw93208qnr_i2c_write(REG_LEARN_OFFSET_REF_WEAR1, flash_data.flash_wear1[1]);
	aw93208qnr_i2c_write(REG_LEARN_RAW_DATA_DET_WEAR1, flash_data.flash_wear1[2]);
	aw93208qnr_i2c_write(REG_LEARN_RAW_DATA_REF_WEAR1, flash_data.flash_wear1[3]);

	status = aw93208qnr_flash_write((uint32_t *)&flash_data, sizeof(struct aw93208qnr_flash_data));
	if (status == AW_OK) {
		AWLOGD("flash write ok");
	} else {
		AWLOGE("flash write err");
	}

	aw93208qnr_i2c_write_bits(REG_SCANCTRL0, AW_SCANCTR_AOTEN_MASK, AW_SCANCTR_AOTEN_EN);

	AW_DELAY(500);

	return (status == AW_OK) ? AW_OK : AW_ERR;
}

#endif

#ifdef LIQUID_DECTET_ENABLE
static void liquid_read_data() {
	uint32_t liquid_rate0 = 0, liquid_rate1 = 0, liquid_rate2 = 0,
			liquid_rate3 = 0, liquid_rate4 = 0, liquid_rate5 = 0,
			liquid_rate6 = 0;
	uint32_t liquid_seg = 0, liquid_height_realtime = 0, liquid_height_report = 0;

	aw93208qnr_i2c_read(REG_LIQUID_RATE0, &liquid_rate0);
	aw93208qnr_i2c_read(REG_LIQUID_RATE1, &liquid_rate1);
	aw93208qnr_i2c_read(REG_LIQUID_RATE2, &liquid_rate2);
	aw93208qnr_i2c_read(REG_LIQUID_RATE3, &liquid_rate3);
	aw93208qnr_i2c_read(REG_LIQUID_RATE4, &liquid_rate4);

	aw93208qnr_i2c_read(REG_LIQUID_RATE5, &liquid_rate5);
	aw93208qnr_i2c_read(REG_LIQUID_RATE6, &liquid_rate6);
	aw93208qnr_i2c_read(REG_LIQUID_SEG, &liquid_seg);
	aw93208qnr_i2c_read(REG_LIQUID_HEIGHT_REALTIME, &liquid_height_realtime);
	aw93208qnr_i2c_read(REG_LIQUID_HEIGHT_REPORT, &liquid_height_report);

	AWLOGD("liquid_rate0 (0x%" PRIx32 "), liquid_rate1 (0x%" PRIx32 "), liquid_rate2 (0x%" PRIx32 "), "
			"liquid_rate3 (0x%" PRIx32 "), liquid_rate4 (0x%" PRIx32 "), liquid_rate5 (0x%" PRIx32 "), "
			"liquid_rate6 (0x%" PRIx32 "), liquid_seg (0x%" PRIx32 "), liquid_height_realtime "
			"(0x%" PRIx32 "), liquid_height_report (0x%" PRIx32 ")\n",
			liquid_rate0, liquid_rate1, liquid_rate2, liquid_rate3, liquid_rate4,
			liquid_rate5, liquid_rate6, liquid_seg, liquid_height_realtime,
			liquid_height_report);
}
#endif
void aw93208qnr_read_irqsrc() {
	uint32_t irqsrc = 0;

	aw93208qnr_i2c_read(REG_IRQSRC, &irqsrc);

	AWLOGD("irqsrc = %08" PRIx32, irqsrc);
}

int32_t aw93208qnr_init(struct aw93208qnr_func *hw_fun)
{
	int32_t ret = -AW_ERR;
	//Upgrade without comparing version numbers
	uint8_t load_fw_mode = AW_COMPARE_VERSION_LOAD;

	AWLOGD("enter");
	AWLOGD("chip type:%s", AW93208QNR_I2C_NAME);
	AWLOGD("version:%s", AW93208QNR_DRIVER_VERSION);
	if ((hw_fun == NULL) || (hw_fun->i2c_func.i2c_r == NULL) || (hw_fun->i2c_func.i2c_w == NULL) ||
		(hw_fun->irq_init == NULL) || (hw_fun->delay == NULL)) {
			AWLOGE("err! para is NULL");
			return ret;
	}

#ifdef AW_OS_USED
	if ((hw_fun->irq_thread_func.set_signal == NULL) ||
		(hw_fun->irq_thread_func.wait_signal_forever == NULL) ||
		(hw_fun->irq_thread_func.create_thread == NULL))
		AWLOGE("err! irq_thread para is NULL");

#endif

#if defined(AW_SPP_USED) && defined(AW_OS_USED)
	if ((hw_fun->spp_func.spp_write == NULL) ||
		(hw_fun->spp_func.spp_init == NULL) ||
		(hw_fun->work_thread_func.create_thread == NULL) ||
		(hw_fun->work_thread_func.set_signal == NULL) ||
		(hw_fun->work_thread_func.wait_signal_forever == NULL)) {
		AWLOGE("err! work_thread_func para is NULL");
		return ret;
	}
#endif

	g_aw93208qnr_func = hw_fun;

	aw93208qnr_Global_var_rst_def_val();

	ret = aw93208qnr_read_chipid();
	switch (ret) {
	case -AW_ERR:
		return ret;
	case -AW_ERR_CHIPID:
		AWLOGE("read chipid failed i2c err, ret=%" PRId32 ", ", ret);
		ret = aw93208qnr_check_chipid();
		if (ret != AW_OK) {
			AWLOGE("nvr chipid err!");
			return -AW_ERR;
		}
	case AW_OK:
	default:
		break;
	}

	ret = aw93208qnr_update_bt_to_flash();
	if (ret == AW_OK) {
		AWLOGI("update boot to flash update fw ok!!!");
	}

	ret = aw93208qnr_soft_reset();
	if (ret != AW_OK) {
		AWLOGE("version_init failed :%" PRId32, ret);
		return -AW_ERR;
	}
	aw93208qnr_read_firmware();

	ret = aw93208qnr_read_chipid();
	if (ret != AW_OK) {
		AWLOGE("chip id error : %" PRId32, ret);
		return -AW_ERR;
	}

	ret = aw93208qnr_init_irq_handle();
	if (ret == -AW_ERR) {
		AWLOGE("init irq_handle failed");
		return -AW_ERR;
	} else if (ret == -AW_ERR_IRQ_INIT) {
		AWLOGE("read_init_over_irq, ret=%" PRId32 ", ", ret);
		aw93208qnr_get_err_info();
		load_fw_mode = AW_DIRECT_LOAD;
		AWLOGE("Firmware abnormal reload");
	} else {
		AWLOGD("read_init_over_irq ok!");
	}

	ret = aw93208qnr_fw_update(load_fw_mode);
	if (ret != AW_OK) {
		ret = aw93208qnr_update_err_handle();
		if (ret != AW_OK) {
			aw93208qnr_read_firmware();
			return -AW_ERR;
		} else {
			aw93208qnr_read_firmware();
			goto aw93208qnr_part_porc_load;
		}
	} else {
		aw93208qnr_read_firmware();
		AWLOGE("aw93208qnr_fw_update ok!");
	}
aw93208qnr_part_porc_load:
	g_aw93208qnr_func->irq_init(aw93208qnr_irq_cb);

#ifdef AW_OS_USED
	//as some platform do not support operate i2c in intn or timer,
	//so this thread is necessary. timer's or intn's callback will send
	//signal to this thread.  opreations about i2c will be done in this thread.
	g_aw93208qnr_func->irq_thread_func.create_thread(aw93208qnr_irq_thread_cb);
#ifdef AW_SPP_USED
	g_aw93208qnr_func->work_thread_func.create_thread(aw93208qnr_work_thread_cb);
	g_aw93208qnr_func->spp_func.spp_init(aw93208qnr_spp_cmd_handler);
#endif

#endif

	ret = aw93208qnr_para_loaded();
	if (ret != AW_OK) {
		AWLOGE("aw93208qnr_para_loaded failed :%" PRId32, ret);
		return -AW_ERR;
	}

	AWLOGD("aw93208qnr init ok!");

	return 0;
}
