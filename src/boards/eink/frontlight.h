#ifndef EINK_FRONTLIGHT_H
#define EINK_FRONTLIGHT_H
/* The Paper Mono's frontlight, as CrossPlay left it (frontlight.cpp). A
 * board without one compiles both to nothing. */
#ifdef __cplusplus
extern "C" {
#endif
/* At boot, once the card is mounted and before the input task reads the
 * I2C bus the light's PMIC shares. */
void frontlight_begin(void);
/* Off, before the power is cut. */
void frontlight_off(void);
#ifdef __cplusplus
}
#endif
#endif
