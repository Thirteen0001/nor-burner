#include "ui_wait_insert.h"
#include "wait_insert_anim.h"
#include "lcd_spi_169.h"
#include "lcd_fonts.h"
#include "session.h"
#include "board_id.h"
#include "FreeRTOS.h"
#include "task.h"

/* Indexed framebuffer. Frame0 = full RLE; later frames = delta vs previous. */
static uint8_t s_idx[WAIT_INSERT_W * WAIT_INSERT_H];
static uint16_t s_line[WAIT_INSERT_W];
static uint16_t s_frame_idx;
static uint8_t s_active;       /* 1 = playing wait-insert anim */
static uint8_t s_have_frame;
static uint8_t s_inserted_drawn;
static uint8_t s_inserted_valid;   /* last drawn subtitle state */
static uint16_t s_inserted_profile; /* last drawn model when valid */

extern void LCD_WriteBuff(uint16_t *DataBuff, uint16_t DataSize);

/* GBK strings (Keil / FanKe LCD driver expects 2-byte GBK Chinese). */
static char s_title_ins[] = {0xD2, 0xD1, 0xB2, 0xE5, 0xC8, 0xEB, 0};             /* 已插入 */
static char s_sub_ok[]   = {0xCA, 0xB6, 0xB1, 0xF0, 0xB3, 0xC9, 0xB9, 0xA6, 0}; /* 识别成功 */
static char s_sub_unk[]  = {0xCE, 0xB4, 0xD6, 0xAA, 0xC9, 0xE8, 0xB1, 0xB8, 0}; /* 未知设备 */

/* ASCII model names shown in screen center when recognized. */
static const char s_model_tsop[] = "TSOP48/56";
static const char s_model_fx5u[] = "FX5U";
static const char s_model_iqr[]  = "IQ-R / Q";

static void blit_indexed_full(const uint8_t *idx)
{
	uint16_t y;

	LCD_SetAddress(0, 0, WAIT_INSERT_W - 1, WAIT_INSERT_H - 1);
	for (y = 0; y < WAIT_INSERT_H; y++) {
		WaitInsert_IndexLineToRGB565(idx + (uint32_t)y * WAIT_INSERT_W, s_line, WAIT_INSERT_W);
		LCD_WriteBuff(s_line, WAIT_INSERT_W);
		if ((y & 0x0Fu) == 0x0Fu) {
			taskYIELD();
		}
	}
}

static int decode_to_sidx(uint16_t idx)
{
	int rc;

	if (idx == 0) {
		rc = WaitInsert_DecodeFrame(0, s_idx);
		s_have_frame = (rc == 0) ? 1U : 0U;
		return rc;
	}
	if (!s_have_frame) {
		uint16_t i;
		rc = WaitInsert_DecodeFrame(0, s_idx);
		if (rc != 0) {
			s_have_frame = 0;
			return rc;
		}
		s_have_frame = 1U;
		for (i = 1; i <= idx; i++) {
			rc = WaitInsert_DecodeFrame(i, s_idx);
			if (rc != 0) {
				s_have_frame = 0;
				return rc;
			}
		}
		return 0;
	}
	rc = WaitInsert_DecodeFrame(idx, s_idx);
	if (rc != 0) {
		s_have_frame = 0;
		return rc;
	}
	return 0;
}

static void restart_anim(void)
{
	s_frame_idx = 0;
	s_have_frame = 0;
	s_active = 1;
	s_inserted_drawn = 0;
	LCD_SetDirection(Direction_H_Flip);
	if (decode_to_sidx(0) == 0) {
		blit_indexed_full(s_idx);
	}
}

static const char *model_name_for_profile(uint16_t profile)
{
	if (profile == BOARD_PROFILE_TSOP48_56) {
		return s_model_tsop;
	}
	if (profile == BOARD_PROFILE_FX5U_CPU) {
		return s_model_fx5u;
	}
	if (profile == BOARD_PROFILE_IQR_Q) {
		return s_model_iqr;
	}
	return 0;
}

static uint16_t ascii_len(const char *s)
{
	uint16_t n = 0;
	if (s == 0) {
		return 0;
	}
	while (s[n] != 0) {
		n++;
	}
	return n;
}

static void draw_inserted_screen(uint8_t valid, uint16_t profile)
{
	const char *sub;
	const char *model;
	uint16_t title_w = 24U * 3U; /* 已插入 */
	uint16_t sub_w = 24U * 4U;   /* 识别成功 / 未知设备 */
	uint16_t x1 = (WAIT_INSERT_W - title_w) / 2U;
	uint16_t x2 = (WAIT_INSERT_W - sub_w) / 2U;
	uint16_t y1 = 8;
	uint16_t y2 = 8 + 24 + 10;
	uint16_t n;
	uint16_t model_w;
	uint16_t mx;
	uint16_t my;

	LCD_SetDirection(Direction_H_Flip);
	LCD_SetBackColor(0xFF121620);
	LCD_Clear();

	/* Title */
	LCD_SetTextFont(&CH_Font24);
	LCD_SetColor(0xFF8CD2FF);
	LCD_DisplayText(x1, y1, s_title_ins);

	/* Subtitle: 识别成功 / 未知设备 (unchanged logic) */
	sub = valid ? s_sub_ok : s_sub_unk;
	LCD_SetColor(valid ? 0xFF28C850 : 0xFFFFAA5A);
	LCD_DisplayText(x2, y2, (char *)sub);

	/*
	 * Model name: larger than title (ASCII_Font32 = 32px vs title CH_Font24).
	 * True center of 280x240; same blue as title; 1px X double-draw for weight.
	 */
	if (valid) {
		model = model_name_for_profile(profile);
		if (model != 0) {
			n = ascii_len(model);
			model_w = (uint16_t)(n * 16U); /* ASCII_Font32 width per char */
			mx = (uint16_t)((WAIT_INSERT_W - model_w) / 2U);
			my = (uint16_t)((WAIT_INSERT_H - 32U) / 2U);
			LCD_SetAsciiFont(&ASCII_Font32);
			LCD_SetColor(0xFF8CD2FF); /* same blue as title 已插入 */
			LCD_DisplayString(mx, my, (char *)model);
			LCD_DisplayString((uint16_t)(mx + 1U), my, (char *)model);
		}
	}

	s_inserted_drawn = 1;
	s_inserted_valid = valid ? 1U : 0U;
	s_inserted_profile = valid ? profile : 0U;
}

void UiWaitInsert_Init(void)
{
	/*
	 * Keep Direction_H_Flip (MADCTL 0xA0): user confirmed upright landscape.
	 * Logic size remains 280x240. Wait-insert anim resource unchanged.
	 */
	LCD_SetDirection(Direction_H_Flip);
	restart_anim();
}

void UiWaitInsert_Task(void *arg)
{
	session_state_t st;
	const board_id_info_t *info;
	uint8_t valid;
	uint16_t profile;

	(void)arg;
	UiWaitInsert_Init();

	for (;;) {
		st = Session_GetState();
		if (st == SESSION_ST_SAFE || st == SESSION_ST_PROBE) {
			/* No board / probing: play wait-insert anim. */
			if (!s_active) {
				restart_anim();
			} else {
				s_frame_idx++;
				if (s_frame_idx >= WAIT_INSERT_FRAMES) {
					s_frame_idx = 0;
					s_have_frame = 0;
				}
				if (decode_to_sidx(s_frame_idx) == 0) {
					blit_indexed_full(s_idx);
				} else {
					s_active = 0;
					s_have_frame = 0;
				}
			}
			vTaskDelay(pdMS_TO_TICKS(WAIT_INSERT_DELAY_MS));
		} else {
			/* ARMED/BUSY: 已插入 + 识别成功/未知设备; center model if valid */
			s_active = 0;
			info = BoardId_Last();
			valid = (info != 0 && info->valid && !info->blank) ? 1U : 0U;
			profile = (info != 0) ? info->board_id : 0U;
			if (!s_inserted_drawn || s_inserted_valid != valid ||
			    (valid && s_inserted_profile != profile)) {
				draw_inserted_screen(valid, profile);
			}
			vTaskDelay(pdMS_TO_TICKS(100));
		}
	}
}
