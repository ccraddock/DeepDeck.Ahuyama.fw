#ifndef TFT_U8G2_H_
#define TFT_U8G2_H_

#include "u8g2.h"

/**
 * @brief Make u8g2 draw on the TFT. Call init_tft() first.
 */
void tft_u8g2_setup(u8g2_t *u8g2, const u8g2_cb_t *rotation);

#endif /* TFT_U8G2_H_ */
