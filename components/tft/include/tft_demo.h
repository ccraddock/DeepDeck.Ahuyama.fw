#ifndef TFT_DEMO_H_
#define TFT_DEMO_H_

#include <stdint.h>

/**
 * @brief Draw one of the full screen demo images
 *
 * @param index which image. Wraps around, so a plain counter works.
 * @return how long the drawing took, in microseconds
 */
uint32_t tft_demo_draw(uint32_t index);

#endif /* TFT_DEMO_H_ */
