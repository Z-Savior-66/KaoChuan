/**
 * @file    cfg_store.h
 * @brief   运行参数持久化（Flash 末页，带魔数 + CRC16）
 */

#ifndef __CFG_STORE_H__
#define __CFG_STORE_H__

#include "app_cfg.h"

#ifdef __cplusplus
extern "C" {
#endif

/** 上电时调用：读 Flash → 写入 g_cfg 与各链路参数。校验失败一律回默认，绝不阻塞启动。 */
void cfg_store_apply(void);

/** CMD_SAVE_CONFIG */
void cfg_store_save(void);

/** CMD_RESET_CONFIG：擦除并回默认 */
void cfg_store_reset(void);

uint8_t cfg_store_valid(void);

#ifdef __cplusplus
}
#endif
#endif /* __CFG_STORE_H__ */
