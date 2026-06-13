#ifndef _AW93208QNR_H_
#define _AW93208QNR_H_

#include "aw_type.h"
#include <string.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include "aw_cap_config.h"


#ifdef __cplusplus
extern "C" {
#endif

#define AW93208QNR_I2C_DEV_ADDR			(0x12)
#define AW93208QNR_READ_IRQ_STAT	    (2)

#define AW93208QNR_I2C_RETRIES				(3)
#define AW_REG_DATA_LEN						(4)
#define AW_REG_ADDR_LEN					(2)
#define AW_TX_BUF_LEN						(AW_REG_DATA_LEN +  AW_REG_ADDR_LEN)

typedef int32_t (*aw93208qnr_i2c_w_t)(uint8_t *, uint32_t);
typedef int32_t (*aw93208qnr_i2c_r_t)(uint8_t *, uint8_t, uint8_t *, uint32_t);
typedef int32_t (*aw93208qnr_flash_w_t)(uint32_t *pData, uint32_t Size);
typedef int32_t (*aw93208qnr_flash_r_t)(uint32_t *pData, uint32_t Size);
typedef void (*aw93208qnr_irq_init_t)(void(*)(void));
typedef void (*aw93208qnr_create_thread_t)(void (*)(void));
typedef void (*aw93208qnr_set_signal_t)(uint32_t);
typedef uint32_t (*aw93208qnr_wait_signal_forever_t)(void);
typedef void (*aw93208qnr_delay_t)(uint32_t);

typedef void (*aw93208qnr_spp_write_t)(uint8_t *buf, uint16_t length);
typedef void (*aw93208qnr_spp_init_t)(void (*)(uint8_t *, uint16_t));

struct aw93208qnr_i2c_func {
	aw93208qnr_i2c_r_t i2c_r;
	aw93208qnr_i2c_w_t i2c_w;
};

struct aw93208qnr_flash_func {
	aw93208qnr_flash_r_t flash_r;
	aw93208qnr_flash_w_t flash_w;
};

struct aw93208qnr_spp_func {
	aw93208qnr_spp_write_t spp_write;
	aw93208qnr_spp_init_t spp_init;
};

struct aw93208qnr_thread_func {
	aw93208qnr_create_thread_t create_thread;
	aw93208qnr_set_signal_t set_signal;
	aw93208qnr_wait_signal_forever_t wait_signal_forever;
};


struct aw93208qnr_func {
	struct aw93208qnr_i2c_func i2c_func;
	struct aw93208qnr_flash_func flash_func;
	aw93208qnr_irq_init_t irq_init;
#ifdef AW_OS_USED
	struct aw93208qnr_thread_func irq_thread_func;
#endif
	aw93208qnr_delay_t delay;
#if defined(AW_SPP_USED) && defined(AW_OS_USED)
	struct aw93208qnr_spp_func spp_func;
	struct aw93208qnr_thread_func work_thread_func;
#endif
};
#define AW_SPP_SEND_BUF_MAX_SIZE			(255)
#define AW_SPP_PACK_END_LEN					(10)
#define AW_SPP_PACK_END_LEN_V1					(11)
/************************************************/

#define AW_PROT_HEAD_MAX_SZIE				(0x40)
#define AW_VCC_MIN_UV						(1700000)
#define AW_VCC_MAX_UV						(3600000)
#define AW93208QNR_CHIP_MIN_VOLTAGE			(1600000)
#define AW_RETRIES							(5)
#define AW_POWER_ON_DELAY_MS				(25)
#define REG_MCFG_DELAY_MS					(20)

#define AW_IRQ_DELAY_MS						(100)
#define AW_POWER_ON_SYSFS_DELAY_MS			(5000)

#define REG_RSTNALL_VAL						(0x3c)

#define TRANSFER_SEQ_LEN					(4)
#define TRANSFER_DTS_ADDR_LEN				(4)

#define LEN_BYTE_2							(2)
#define LEN_BYTE_4							(4)
#define INIT_OVER_IRQ						(1)
#define INIT_OVER_IRQ_OK					(1)
#define INIT_OVER_IRQ_ERR					(0)
#define SOFT_RST_OK							(1)
#define UPDATE_FRIMWARE_OK					(1)

#define AW93208QNR_AWRW_OffSET				(20)
#define AW93208QNR_AWRW_DATA_WIDTH			(5)
#define AW_DATA_OffSET_2					(2)
#define AW_DATA_OffSET_3					(3)
#define AW_CHANNEL_NUM_MAX					(8)

#define AW_FINE_ADJUST_STEP0				(165)
#define AW_COARSE_ADJUST_STEP0				(9900)
#define AW93208QNR_STEP_LEN_UNSIGNED_CAP_ENLARGE (10000)

#define AW_FINE_ADJUST_STEP1				(330)
#define AW_COARSE_ADJUST_STEP1				(19800)
#define AW_CFG_REG_STEP						(0xBC)
#define AW_PARA_TIMES						(10000.0)

#define AW_I2C_RW_RETRY_TIME_MIN			(2000)
#define AW_I2C_RW_RETRY_TIME_MAX			(3000)

#define AW_FLASH_DEFAULT_VAL				(0xffffffff)

#define AW_PROT_STOP_WAIT_IRQ_CYCLES		(100)
#define AW_REG_UPDATA_DIS_MASK				(0x00ffffff)
#define AW_AFECFG3_CVMULTUALMOD				(11)
#define AW_AFECFG3_CVOFF2X					(10)
#define AW_CH_NUM_MAX						(8)
#define AW_REMOVE_FLOAT_COEF				(1024)

#define AW_SCANCTR_AOTEN_MASK				(~(0xff << 8))
#define AW_SCANCTR_AOTEN_EN					(0xff << 8)

#define AW_REG_MCFG							(0x4444)
#define AW_REG_ACESS_EN						(0xff20)
#define AW_REG_BOOTLOADER_ACTIVER			(0x4748)
#define AW_REG_MCFG							(0x4444)
#define AW_REG_RSTNALL						(0xff18)
#define AW_CPU_HALT							(0x00010000)
#define AW_ACC_PERI							(0x3c00ffff)
#define AWDIS_HARD_BT_MODE					(0x00000000)
#define AW_CPU_RUN							(0x00000000)
#define AW_RSTNALL							(0x0000003c)

#define REG_SLDDATA1_LONG_PRESS_LEAVE_BIT	(29)
#define REG_SLDDATA1_SUPER_PRESS_BIT		(28)
#define REG_SLDDATA1_LONG_PRESS_BIT			(27)
#define REG_SLDDATA1_TREBLE_CLICK_BIT		(26)
#define REG_SLDDATA1_DOUBLE_CLICK_BIT		(25)
#define REG_SLDDATA1_TSINGED_CLICK_BIT		(24)
#define REG_SLDDATA1_SLIDE_BIT				(17)
#define REG_SLDDATA1_NORMDIRECTIONST_BIT	(19)
#define REG_SLDDATA1_NORMSPEEDST_BIT		(18)
#define REG_SLDDATA1_MOVEDIRECTION_BIT		(16)

#define REG_CMD_SEND_CLEND_CMD				(0xc)

/********aw93208qnr_reg_mode_update start********/

#define AW_CHECK_EN_VAL						(0x20222022)
#define AW_FW_CHECKSUM_EN_ADDR				(0x10003FF8)

#define AW_BT_CHECK_LEN						(0x7f8)
#define AW_BT_CHECK_EN_ADDR					(0x07F8)
#define AW_BT_CHECK_CODE_ADDR				(0x07FC)

#define AW_FW_CHECK_LEN						(0x37f8)
#define AW_FW_CHECK_EN_ADDR					(0x3FF8)
#define AW_FW_CHECK_CODE_ADDR				(0x3FFC)

#define AW_BT_TR_START_ADDR					(0x0000)

#define AW_BT_CHECK_START_ADDR				(0x0000)

#define AW_FW_TR_START_ADDR					(0x0800)

#define AW_FW_CHECK_START_ADDR				(0x0800)

#define SOCTOR_SIZE							(128)
#define AW_CACHE_LEN						(0x1000)

#define REG_SLDDATA2_CONDIRECTIONST_BIT		(26)
#define REG_SLDDATA2_CONSLIDEST_BIT			(25)
#define REG_SLDDATA2_CIRCLEDIRECTION_BIT	(24)
#define REG_SLDDATA2_CIRCLETIMES_BIT		(16)
#define REG_SLDDATA2_SLIDEPOSITION_BIT		(0)

#define AW_GET_BYTE							(8)
#define AW_GET_HALF_WORD					(16)

#ifndef LIQUID_DECTET_ENABLE
enum AW93208QNR_IRQSRC {
	REG_IRQSRC_INITOVERIRQ_BIT,
	REG_IRQSRC_PROXANYIRQ_BIT,
	REG_IRQSRC_EXITPROXANYIRQ_BIT,
	REG_IRQSRC_TOUCHANYIRQ_BIT,
	REG_IRQSRC_EXITTOUCHANYIRQ_BIT,
	REG_IRQSRC_SCANOVERIRQ_BIT,
	REG_IRQSRC_WDTIRQ_BIT,
	REG_IRQSRC_SLD0IRQ_BIT,
	REG_IRQSRC_SLD1IRQ_BIT,
	REG_IRQSRC_SLD2IRQ_BIT,
	REG_IRQSRC_SLD3IRQ_BIT,
	REG_IRQSRC_SLD4IRQ_BIT,
	REG_IRQSRC_SLD5IRQ_BIT,
	REG_IRQSRC_SLD6IRQ_BIT,
	REG_IRQSRC_SLD7IRQ_BIT,
	REG_IRQSRC_WEARIRQ_BIT,
	REG_IRQSRC_COMBTNIRQ_BIT,
	REG_IRQSRC_LEARNOVERWEAR0IRQ_BIT,
	REG_IRQSRC_LEARNOVERWEAR1IRQ_BIT,
};
#else
enum AW93208QNR_IRQSRC {
	REG_IRQSRC_INITOVERIRQ_BIT,
	REG_IRQSRC_PROXANYIRQ_BIT,
	REG_IRQSRC_EXITPROXANYIRQ_BIT,
	REG_IRQSRC_TOUCHANYIRQ_BIT,
	REG_IRQSRC_EXITTOUCHANYIRQ_BIT,
	REG_IRQSRC_SCANOVERIRQ_BIT,
	REG_IRQSRC_WDTIRQ_BIT,
	REG_IRQSRC_LIQUIDIRQ_BIT,

};
#endif

enum AW93208QNR_COMB_BTN_EVENT {
	REG_SYNC_CLICK_EVENT_BIT,
	REG_SYNC_LONGPRESS_EVENT_BIT,
	REG_AYNC_CLICK_EVENT_BIT,
	REG_AYNC_LONGPRESS_EVENT_BIT,
	REG_CLICK_PRESS_EVENT_BIT,
	REG_SYNC_CON_PRESS_EVENT_BIT,
	REG_AYNC_CON_PRESS_EVENT_BIT,
	REG_BTN0_LONGPRESS_ST_BIT,
	REG_BTN1_LONGPRESS_ST_BIT,
	REG_BTN0_CLICK_NUM_BIT,
	REG_BTN1_CLICK_NUM_BIT = 13,
};
#define AW93208QNR_BTN0_CLICK_NUM_MASK		(0x0F)
#define AW93208QNR_BTN1_CLICK_NUM_MASK		(0x0F)

enum AW93208QNR_EVENT_LIST {
	SINGLE_CLICK = 0,
	DOUBLE_CLICK,
	TRIPLE_CLICK,
	LONG_PRESS,
	SUPER_LONG_PRESS,
	LEFT_WAREDS,
	RIGHT_WAREDS,
	WEAR,
	UP_WAREDS,
	DOWN_WAREDS,
	BTN_POS_X,
	BTN_POS_Y,
};

#define AW93208QNR_EVENT_SLIDE_DIR_UP				(1)
#define AW93208QNR_EVENT_SLIDE_DIR_DOWN				(2)
#define AW93208QNR_EVENT_SLIDE_DIR_LEFT				(4)
#define AW93208QNR_EVENT_SLIDE_DIR_RIGHT				(8)

#define AW93208QNR_EVENT_PRESS					(1)
#define AW93208QNR_EVENT_PRESS_LONG				(3)
#define AW93208QNR_EVENT_PRESS_SUPER_LONG				(7)

enum AW93208QNR_UPDATE_MODE {
	BOOT_UPDATE,
	FRIMWARE_UPDATE,
};

struct check_info {
	uint32_t check_len;
	uint32_t flash_check_start_addr;
	uint32_t w_check_en_addr;
	uint32_t w_check_code_addr;
};

struct aw_update_common {
	uint8_t update_flag;
	const uint8_t *w_bin_offset;
	uint32_t update_data_len;
	uint32_t app_version;
	uint32_t flash_tr_start_addr;
	struct check_info *check_info;
};

/********aw93208qnr_reg_mode_update END********/

/*****************aw_type start******************/
#define AW_ABS(x) (((x) > 0) ? (x) : (-(x)))

#define AW_GET_32_DATA(w, x, y, z)	      ((unsigned int)(((w) << 24) | ((x) << 16) | ((y) << 8) | (z)))
#define AW_GET_16_DATA(a, b)			(((uint32_t)(a) << (8)) | ((uint32_t)(b) << (0)))

#define AW_REVERSEBYTERS_U16(value) ((((value) & (0x00FF)) << (8)) | (((value) & (0xFF00)) >> (8)))
#define AW_REVERSEBYTERS_U32(value) ((((value) & (0x000000FF)) << (24)) | ((((value) & (0x0000FF00))) << (8)) | (((value) & (0x00FF0000)) >> (8)) | (((value) & (0xFF000000)) >> (24)))
/*****************aw_type end********************/

/************************************************/
struct aw_fw_load_info {
	uint32_t fw_len;
	const uint8_t *p_fw_data;
	uint32_t app_version;
	uint8_t direct_update_flag;
};

#define PROT_SEND_ADDR						(0x0800)
#define	SEND_ADDR_LEN						(2)

#define AW_PACK_FIXED_SIZE					(12)
#define AW_ADDR_SIZE						(2)

//hecksum_en host->slave
#define AW_HEADER_VAL						(0x02)

#define REG_H2C_TRIG_PARSE_CMD				(0x15)

#define AW_WAIT_IRQ_CYCLES					(10)
#define AW_WAIT_ENTER_SLEEP_MODE			(100)
#define AW_WAIT_ENTER_TR_MODE				(100)
#define AW_ACK_ADDR							(0x1800)
#define INIT_OVER_IRQ_OK					(1)

#define TRANSFER_SEQ_LEN					(4)
#define TRANSFER_DTS_ADDR_LEN				(4)

#define AW_BT_CHECK_SUM_ADDR				(0x07fc)

#define AW_START_CMD_ACK_STATUS				(2)
#define AW_START_CMD_ACK_ADDR_LEN			(2)

#define P_AW_START_CMD_SEND_VALUE			(NULL)
#define AW_START_CMD_SEND_VALUE_LEN			(0)

#define P_AW_ERASE_CHIP_CMD_SEND_VALUE		(NULL)
#define AW_ERASE_CHIP_CMD_SEND_VALUE_LEN	(0)

#define P_AW_RESTORE_CMD_SEND_VALUE			(NULL)
#define AW_RESTORE_CMD_SEND_VALUE_LEN		(0)

#define AW_EN_TR_CHECK_VALUE_LEN			(16)

#define	AW_FLASH_ERASE_CHIO_CMD_ACK_LEN		(4)
#define AW_FLASH_HEAD_ADDR					(0x10000800)

#define AW_NVR_ADDR					(0x10004000)
#define AW_REG_STEP							(0xBC)

#define AW_REG_WST_MODE_SLEEP				(0x03000000)

#define AW_COMPARE_VERSION_LOAD	(0)
#define AW_DIRECT_LOAD			(1)

enum AW93208QNR_FLASH_ADDR {
	FLASH_ADDR_BOOT,
	FLASH_ADDR_FW,
};

enum AW93208QNR_CMP_VAL {
	BIN_VER_EQUAL_SOC_VER,
	BIN_VER_UNEQUAL_SOC_VER,
};

enum AW_MODULE {
	UPDATE_MODULE = 0x01,
	FLASH_MODULE,
	QUERY_MODULE,
};

enum AW_UPDATE_COMMAND {
	UPDATE_START_CMD = 0X01,
	UPDATE_TRANSFER_CMD,
	UPDATE_STOP_CMD,
	UPDATE_RESTORE_FLASHBT_CMD,
};

enum AW_UPDATE_COMMAND_ACK {
	UPDATE_START_CMD_ACK = 0X01,
	UPDATE_RANSFER_CMD_ACK,
	UPDATE_STOP_CMD_ACK,
	UPDATE_RESTORE_FLASHBT_CMD_ACK,
};

enum AW_FLASH_COMMAND {
	FLASH_ERASE_CHIP_CMD = 0X01,
	FLASH_ERASE_SECTOR_CMD,
};

enum AW_FLASH_COMMAND_ACK {
	FLASH_ERASE_CHIP_CMD_ACK = 0X01,
	FLASH_ERASE_SECTOR_CMD_ACK,
};

enum AW_QUERY_COMMAND {
	QUERY_BT_VER_CMD = 0X01,
	QUERY_BT_DATE_CMD,
	QUERY_ERR_CODE_CMD,
	QUERY_PST_CMD,
	QUERY_CACHE_CMD,
};

enum AW_QUERY_COMMAND_ACK {
	QUERY_BT_VER_CMD_ACK = 0X01,
	QUERY_BT_DATE_CMD_ACK,
	QUERY_ERR_CODE_CMD_ACK,
	QUERY_PST_CMD_ACK,
	QUERY_CACHE_CMD_ACK,
};

struct aw_soc_protocol {
	uint16_t header;
	uint16_t size;
	uint32_t checksum;
	uint8_t module;
	uint8_t command;
	uint16_t length;
	uint8_t value[0];
};
/************************************************/

#define AW93208QNR_OFFSET_MAX						(1000)
#define AW93208QNR_OFFSET_MIN						(100)
#define AW93208QNR_CAP_MIN							(-6.5f)
#define AW93208QNR_CAP_MAX							(6.5f)
#define AW93208QNR_DIFF_PROX_MIN					(0)
#define AW93208QNR_DIFF_PROX_MAX					(1000000)

enum aw93208qnr_err_code {
	AW_OK,
	AW_ERR,
	AW_ERR_CHIPID,
	AW_ERR_IRQ_INIT,
	AW_PROT_UPDATE_ERR,
};

enum aw_i2c_flags {
	I2C_WR,
	I2C_RD,
};

enum AW93208QNR_CHIP_ID_VALUE {
	AW93208QNR_CHIP_ID = 0x20223208,
	AW93203CSR_CHIP_ID = 0x20223203,
	AW93205DNR_CHIP_ID = 0x20223205,
	AW93208CSR_CHIP_ID = 0x20223207,
	AW93208_CHIP_ID    = 0x20226208,
};

enum AW93208QNR_OPERAION_MODE {
	AW93208QNR_ACTIVE_MODE = 1,
	AW93208QNR_SLEEP_MODE,
	AW93208QNR_DEEPSLEEP_MODE,
	AW93208QNR_WEAR_AUTO_LEARN_MODE = 0xA,
	AW93208QNR_MODE_ERR,
};

enum AW93208QNR_UPDATE_FW_MODE {
	AGREEMENT_UPDATE_FW,
	REG_UPDATE_FW,
};

enum AW93208QNR_HOST_IRQ_STAT {
	IRQ_ENABLE,
	IRQ_DISABLE,
};

struct aw_channels_info {
	uint8_t used;
	uint32_t last_channel_info;
	struct input_dev *input;
	uint8_t name[20];
};

struct aw_awrw_info {
	uint8_t rw_flag;
	uint8_t addr_len;
	uint8_t data_len;
	uint8_t reg_num;
	uint32_t i2c_tranfar_data_len;
	uint8_t *p_i2c_tranfar_data;
};

enum AW_UPDATE_FW_STATE {
	SEND_UPDTAE_CMD,
	SEND_START_CMD,
	SEND_ERASE_SECTOR_CMD,
	SEND_UPDATE_FW_CMD,
	SEND_UPDATE_CHECK_CODE_CMD,
	SEND_RESTORE_CMD,
	SEND_STOP_CMD,
};

enum AW_PROT_UPDATE_FW_DELAY_TIME {
	SEND_UPDTAE_CMD_DELAY_MS = 1,
	SEND_START_CMD_DELAY_MS = 3,
	SEND_ERASE_SECTOR_CMD_DELAY_MS = 6,
	SEND_UPDATE_FW_CMD_DELAY_MS = 100,
	SEND_UPDATE_CHECK_CODE_CMD_DELAY_MS = 1,
	SEND_RESTORE_CMD_DELAY_MS = 27,
	SEND_STOP_CMD_DELAY_MS = 25,
};

enum AW_PROT_RECV_LEN {
	SEND_START_CMD_RECV_LEN = 8,
	SEND_ERASE_CHIP_CMD_RECV_LEN = 4,
	SEND_UPDATE_FW_CMD_RECV_LEN = 8,
	SEND_UPDATE_CHECK_CODE_CMD_RECV_LEN = 4,
	SEND_RESTORE_CMD_RECV_LEN = 4,
};

#define AW_EN					(0x01)
#define SLIDE_EN				(1)
#define LINGER_SLIDER				(0)
#define SLIDER_REUSED				(1)
#define NORMAL_SLIDE				(0)
#define SLIDE_NUM				(3)
#define PACKS_IN_ONE_COMM			(2)
#define AW93208QNR_DATA_CLEAR			(0)
#define AW93208QNR_CHANNEL_MAX			(5)
#define AW93208QNR_CPU_WORK_MASK		(1)
#define AW93208QNR_ALGO_RUN_INTERVAL		(20)
#define AW93208QNR_ALGO_RUN			(1)
#define AW93208QNR_SPP_CURVE_RUN		(2)
#define AW93208QNR_READ_IRQ_STAT		(2)
#define AW93208QNR_FAR_AWAY_APPORACH_ENABLE	(0x00000006)
#define AW93208QNR_FAR_AWAY_APPORACH_DISABLE	(0x00000000)
#define AW93208QNR_POLLING_MAX_TIME		(500)
#define AW_CHIP_CAP				(3)
#define AW_SAR_STATUS_LEN			(12) /*single click,double click,trip click,long press,super press,lift,right,wear,up,down,backup1,backup2*/
#define AW_SAR_REG_LEN				(16) //reg len : 16bits
#define AW_SAR_DATA_LEN				(32) //data len : 32bits

#define AW93208QNR_CURVER_LEN			(12)
#define AW_CURVE_DATA_LEN			(48) //curve len : 32bits
#define AW_COMM_CYCLE				(90)
#define DATA_MAX_LEN				(512)
#define AW_SPP_REG_MAX_NUM			(10)
#define SAR_REG_DATA_LEN			(4)
#define SAR_APP_CURVE_CNT			(4)
#define VIRTUAL_REG_NUM			 	(10)
#define VIRTUAL_REG_BUF_LEN		     (VIRTUAL_REG_NUM * SAR_REG_DATA_LEN) //10 word
#define AW93208QNR_REPORT_POS_DISTANCE_NUMS	(2)
#define AW_SAR_SPP_ONE_PACK_LEN		 (SAR_APP_CURVE_CNT * AW_CURVE_DATA_LEN + VIRTUAL_REG_BUF_LEN +\
		AW_SAR_STATUS_LEN + (AW93208QNR_REPORT_POS_DISTANCE_NUMS * 2) * SAR_REG_DATA_LEN)
#define AW_CAP_IRQ_EVENT_REPORT_LEN				(102)
#define AW_CAP_IRQ_CURVEL_INDEX					(6)
#define AW_REMOVE_DECIMAL_BITS					(10)
#define AW93208QNR_REDUNDANCY_DATA_LEN_V1				(11)

/*The offset address of the data in the app protocol start*/
#define PROTOCOL_RAWDATA_OFFSET					(0)
#define PROTOCOL_VALIDDATA_OFFSET				(48)
#define PROTOCOL_BASELINEDATA_OFFSET				(96)
#define PROTOCOL_DIFFDATA_OFFSET				(144)
#define PROTOCOL_VIRTUAL_OFFSET					(192)
#define PROTOCOL_EVENT_OFFSET					(232)
/*The offset address of the data in the app protocol end*/

#define AW_GET_REG_ACTIVE_VAL					(0x1000000)
#define AW_GET_REG_SLEEP_VAL					(0x3000000)
#define AW_GET_REG_DEEPSLEEP_VAL				(0x0)
#define AW_MAX_SCAN_PERRIOD						(50)

#define AW_FLASH_ERASE_SECTOR_START_ADDR		(0x10000800)
#define AW_SECTOR_SIZE							(128)
#define AW_ERASE_SECTOR_CNT						(112 - 1)

#define AW_PRESS_SLD_BIT						(0x0F)
#define AW_CLICK_NUM_BIT						(0x3F)
#define AW_SLIDE_DIR_BIT						(0x0F)
#define AW_TOUCH_TIME_BIT						(0x3FFF)


enum aw93208qnr_bit {
	AW_BIT0,
	AW_BIT1,
	AW_BIT2,
	AW_BIT3,
	AW_BIT7 = 7,
	AW_BIT8 = 8,
	AW_BIT16 = 16,
	AW_BIT24 = 24,
	AW_BIT28 = 28,
	AW_BIT32 = 32,
};

enum {
	AW_APP_CMD_GET_DEVICE_INFO = 0x00,
	AW_APP_CMD_GET_CURVE_DATA = 0x01,
	AW_APP_CMD_READ_REG = 0x02,
	AW_APP_CMD_WRITE_REG = 0x03,
	AW_APP_CMD_GET_ALGO_PARA = 0x04,
	AW_APP_CMD_SET_ALGO_PARA = 0x05,
	AW_APP_CMD_IRQ_STATE_INPUT = 0x06,
	AW_APP_CMD_IRQ_EVENT_INPUT = 0x07,

	AW_APP_CMD_OFFSET_CALI = 0xa0,
	AW_APP_CMD_DIFF_TO_AIR = 0xa1,
	AW_APP_CMD_DIFF_APPROACH = 0xa2,
	AW_APP_CMD_SHORT_CIRCUIT = 0xa3,
	AW_APP_CMD_SET_DIFF_TH = 0xa4,
};

typedef enum {
	APK_VALID_DATA_HEADER = 3,
	APK_VALID_DATA_HEADER_V1 = 4,
	APK_HEADER = 0x3A,
	OFFSET = 0x82,
	NOISE,
	SIGNAL_RAW_0,
	SIGNAL_RAW_1,
	VERIFY_0,
	VERIFY_1,
	DYNAMIC_CALI = 0x8C,
	APK_END0 = 0x0D,
	APK_END1 = 0x0A,
} CALI_FLAG_T;

enum aw93208qnr_word {
	AW_BIT_0_1_EN = 0x03,
	AW_ONE_BYTE_1 = 0xff,
	AW_BIT_10_EN = 0x00000400,
	AW_BIT_11_EN = 0x00000800,
	AW_BIT_12_EN = 0x00001000,
	AW_HALF_WORD_1 = 0xffff,
	AW_THREE_BYTE_1 = 0xffffff,
	AW_ONE_WORD_1 = 0xffffffff,
};

enum aw93208qnr_slide_dir {
	SLIDE_UP = 0x01,
	SLIDE_DOWN = 0x02,
	SLIDE_LEFT = 0x04,
	SLIDE_RIGHT = 0x08,
};

enum aw93208qnr_irq_porx_position {
	TRIGGER_FAR,
	TRIGGER_TH0,
	TRIGGER_TH1 = 0x03,
};

typedef struct aw_app_prf {
	uint8_t cmd;
	uint8_t dat[DATA_MAX_LEN];
	uint8_t len;
} aw_app_prf_t;

struct aw_bt_and_fw_info {
	uint8_t update_flag;
	uint32_t fw_bin_version;
	uint32_t fw_version;
	uint32_t fw_checksum;
	uint32_t bt_version;
	uint32_t bt_date;
	uint32_t bt_checksum;
	uint32_t bt_bin_version;
};

#define SLIDE_STORE_BIT		(7)

struct aw93208qnr_Conti_slide {
	uint8_t condirectionst;
	uint8_t circledirction;
	uint8_t clrcle_times;
	uint16_t slide_postion;
};

struct aw93208qnr_irq_status {
	uint8_t click;
	uint8_t press;
	uint8_t long_press;
	uint8_t super_long_press;
	uint8_t left_wareds;
	uint8_t right_wareds;
	uint8_t wear;
	uint8_t up_wareds;
	uint8_t down_wareds;
	uint8_t btn_pos_x;
	uint8_t btn_pos_y;
	uint16_t finger_type;

	uint8_t long_press_leave;
	uint8_t prox_stat_th_0;
	uint8_t prox_stat_th_1;
	int32_t slide_distance;


	uint8_t wear_stat;
	uint8_t touch_leave_event;
	uint8_t touch_event;
	uint8_t slide_direction;
	uint8_t click_num;
	uint8_t press_event;
	int16_t touch_time;

	struct aw93208qnr_Conti_slide Conti_slide;
};

struct aw93208qnr_flash_data {
	uint32_t flash_wear0[4];
	uint32_t flash_wear1[4];
};


int32_t aw93208qnr_init(struct aw93208qnr_func *hw_fun);

/**
 * @brief chip mode operation
 *
 * @param mode: ACTIVE_MODE: 0x01, SLEEP_MODE:0x02, DEEPSLEEP_MODE: 0x03
 */
void aw93208qnr_mode_operation_set(enum AW93208QNR_OPERAION_MODE mode);

/**
 * @brief Set Chip Calibration
 */
enum AW93208QNR_OPERAION_MODE aw93208qnr_mode_operation_get(void);

/**
 * @brief Get current mode
 */
void aw93208qnr_set_cali(void);

/**
 * @brief Obtain diff values of each channel of the chip
 *
 * @param p_diff diff value array
 * @param diff_arr_len The array length indicates the number of channels
 * @return 0 is success
 */
void aw93208qnr_diff_get(int32_t *p_diff);

/**
 * @brief Obtain parasitic capacitance values of each channel of the chip
 *
 * @param offset_arr Parasitic capacitance value array
 * @param arr_len The array length indicates the number of channels
 *
 * Note: The true value needs to be reduced by 1000 times
 */
void aw93208qnr_parasitic_cap_get(uint32_t *offset_arr, uint32_t arr_len);

/**
 * @brief this func detect if any channel connected to vdd or gnd.
 *
 * @return The test returns 0 normally,
 */
int32_t aw93208qnr_short_circuit_detect(void);

/**
 * @brief Obtain the slid x direction first position value
 *
 * @param first_pos_x:Address for x direction first position value array
 * @param sldx:  which of sld
 */
int32_t aw93208qnr_get_first_position_x_sldx(uint32_t *first_pos_x, uint32_t sldx);

/**
 * @brief Obtain the slid y direction first position value
 *
 * @param first_pos_x:Address for y direction first position value array
 * @param sldx:  which of sld
 */
int32_t aw93208qnr_get_first_position_y_sldx(uint32_t *first_pos_y, uint32_t sldx);

/**
 * @brief Obtain the slid x direction now position value
 *
 * @param first_pos_x:Address for x direction now position value array
 * @param sldx:  which of sld
 */
int32_t aw93208qnr_get_now_position_x_sldx(uint32_t *now_pos_x, uint32_t sldx);

/**
 * @brief Obtain the slid y direction now position value
 *
 * @param first_pos_x:Address for y direction now position value array
 * @param sldx:  which of sld
 */
int32_t aw93208qnr_get_now_position_y_sldx(uint32_t *now_pos_y, uint32_t sldx);

/**
 * @brief Obtain the slid x direction move distance value
 *
 * @param first_pos_x:Address for x direction move distance value array
 * @param sldx:  which of sld
 */
int32_t aw93208qnr_get_movedistance_x_sldx(uint32_t *movedistance_x, uint32_t sldx);

/**
 * @brief Obtain the slid y direction move distance value
 *
 * @param first_pos_x:Address for y direction move distance value array
 * @param sldx:  which of sld
 */
int32_t aw93208qnr_get_movedistance_y_sldx(uint32_t *movedistance_y, uint32_t sldx);
 void aw93208qnr_wear_auto_learn();
 void aw93208qnr_wear_open_cali(uint32_t *mode_cfg_wear0, uint32_t *mode_cfg_wear1);
 void aw93208qnr_read_irqsrc();
 AW_S32 aw93208qnr_wear_open_data_init();
#ifdef __cplusplus
}
#endif
#endif
