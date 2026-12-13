#ifndef NEXT_WIFI_H
#define NEXT_WIFI_H

#include <stdbool.h>
#include <stdint.h>

typedef struct NextWifi NextWifi;

typedef struct NextUartState {
    uint32_t divisor[2];
    uint8_t frame[2], control;
} NextUartState;

typedef struct NextUartInfo {
    NextUartState config;
    unsigned rx[2], tx[2];
    bool network, esp_reset, bootloader, listening, connected, routed;
} NextUartInfo;

/* Read-only inspection does not acknowledge errors or pop FIFO data. */
void next_wifi_inspect(NextWifi *wifi, NextUartInfo *info);
void next_wifi_restore_config(NextWifi *wifi, const NextUartState *config);
NextWifi *next_wifi_create(void);
void next_wifi_destroy(NextWifi *wifi);
void next_wifi_reset(NextWifi *wifi);
void next_wifi_set_enabled(NextWifi *wifi, bool enabled);
bool next_wifi_is_enabled(NextWifi *wifi);

/* UART time is measured in Fsys/8 ticks, independent of CPU turbo. */
void next_wifi_esp_reset(NextWifi *wifi, bool held, bool bootloader);
/* Bits 0..3 are GPIO14..17. Bit 4 indicates active handshake pins. */
uint8_t next_wifi_pi_pins(const NextWifi *wifi, bool hat);
void next_wifi_pi_input(NextWifi *wifi, bool rx_low, bool cts_high);
void next_wifi_advance(NextWifi *wifi, uint64_t ticks, uint32_t system_clock_hz);
uint8_t next_wifi_interrupt_status(NextWifi *wifi);
bool next_wifi_set_pi_listener(NextWifi *wifi, bool enabled, uint16_t port);
bool next_wifi_pi_listening(const NextWifi *wifi);
void next_wifi_poll_pi(NextWifi *wifi);
void next_wifi_redirect_esp(NextWifi *wifi, bool redirected);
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
