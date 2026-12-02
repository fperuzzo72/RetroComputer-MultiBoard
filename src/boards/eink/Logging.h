/* Logging.h - what freeink-sdk's FrontlightManager expects from the firmware
 * that uses it (CrossPlay has a logging library of its own): its LOG_* lines
 * onto Serial. Only for the Paper Mono's frontlight (frontlight.cpp). */
#pragma once
#include <Arduino.h>
#define LOG_ERR(origin, format, ...) Serial.printf("[ERR] [%s] " format "\n", origin, ##__VA_ARGS__)
#define LOG_INF(origin, format, ...) Serial.printf("[INF] [%s] " format "\n", origin, ##__VA_ARGS__)
#define LOG_DBG(origin, format, ...) do {} while (0)
#ifndef LOG_DEFAULT
#define LOG_DEFAULT 1
#endif
