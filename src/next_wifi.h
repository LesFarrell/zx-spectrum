#ifndef NEXT_WIFI_H
#define NEXT_WIFI_H

#include <stdbool.h>
#include <stdint.h>

typedef struct NextWifi NextWifi;

NextWifi *next_wifi_create(void);
void next_wifi_destroy(NextWifi *wifi);
void next_wifi_reset(NextWifi *wifi);
void next_wifi_set_enabled(NextWifi *wifi, bool enabled);
bool next_wifi_is_enabled(NextWifi *wifi);

/* Advance UART byte framing in 3.5 MHz base-clock ticks. */
void next_wifi_advance(NextWifi *wifi, uint64_t ticks, uint32_t system_clock_hz);
uint8_t next_wifi_interrupt_status(NextWifi *wifi);
bool next_wifi_set_pi_listener(NextWifi *wifi, bool enabled, uint16_t port);
bool next_wifi_pi_listening(const NextWifi *wifi);
void next_wifi_poll_pi(NextWifi *wifi);
void next_wifi_route_pi_uart(NextWifi *wifi, bool routed);
uint8_t next_wifi_read_status(NextWifi *wifi);
uint8_t next_wifi_read_rx(NextWifi *wifi);
void next_wifi_write_tx(NextWifi *wifi, uint8_t value);
uint8_t next_wifi_read_control(NextWifi *wifi);
void next_wifi_write_control(NextWifi *wifi, uint8_t value);
void next_wifi_write_prescaler(NextWifi *wifi, uint8_t value);
uint8_t next_wifi_read_frame(NextWifi *wifi);
void next_wifi_write_frame(NextWifi *wifi, uint8_t value);

#endif /* NEXT_WIFI_H */
