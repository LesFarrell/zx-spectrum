#include <winsock2.h>
#include <windows.h>
#include <stdio.h>

#include "next_wifi.h"

#define CHECK(condition) do { \
    if (!(condition)) { \
        fprintf(stderr, "UART check failed at line %d: %s\n", __LINE__, #condition); \
        passed = false; \
        goto cleanup; \
    } \
} while (0)

int main(void)
{
    const uint32_t system_clock = 28000000;
    NextWifi *wifi = next_wifi_create();
    bool passed = true;
    uint64_t ticks = 0;
    SOCKET peer = INVALID_SOCKET;

    if (wifi == NULL)
        return 1;
    next_wifi_reset(wifi);
    next_wifi_set_enabled(wifi, true);
    next_wifi_advance(wifi, ticks, system_clock);

    /* Divisor 240 at 28 MHz is 30 base ticks per bit. */
    next_wifi_write_prescaler(wifi, 0x81);
    next_wifi_write_prescaler(wifi, 112);
    next_wifi_write_frame(wifi, 0x18); /* 8N1 */
    for (unsigned i = 0; i < 65; ++i)
        next_wifi_write_tx(wifi, 'A');
    CHECK((next_wifi_read_status(wifi) & 0x12) == 0x02);
    next_wifi_advance(wifi, ticks += 299, system_clock);
    CHECK((next_wifi_read_status(wifi) & 0x12) == 0x02);
    next_wifi_advance(wifi, ++ticks, system_clock);
    CHECK((next_wifi_read_status(wifi) & 0x12) == 0);
    next_wifi_advance(wifi, ticks += 63 * 300, system_clock);
    CHECK((next_wifi_read_status(wifi) & 0x12) == 0x10);

    /* Frame reset and Pi UART selection must leave the ESP divisor intact. */
    next_wifi_write_frame(wifi, 0x98);
    next_wifi_write_control(wifi, 0x50);
    next_wifi_write_prescaler(wifi, 17);
    next_wifi_write_frame(wifi, 0x83);
    next_wifi_write_control(wifi, 0);
    CHECK(next_wifi_read_frame(wifi) == 0x18);

    next_wifi_write_frame(wifi, 0x1D); /* 8E2: 12 bits */
    next_wifi_write_tx(wifi, 'T');
    next_wifi_advance(wifi, ticks += 359, system_clock);
    CHECK((next_wifi_read_status(wifi) & 0x10) == 0);
    next_wifi_advance(wifi, ++ticks, system_clock);
    CHECK((next_wifi_read_status(wifi) & 0x10) == 0x10);

    /* The worker echoes these bytes into the timed receive path. */
    CHECK((next_wifi_read_status(wifi) & 0x01) == 0);
    for (unsigned i = 0; i < 200 && (next_wifi_read_status(wifi) & 0x01) == 0; ++i) {
        Sleep(1);
        next_wifi_advance(wifi, ticks += 360, system_clock);
    }
    CHECK(next_wifi_read_rx(wifi) == 'A');

    /* Echo enough data to fill and overflow the 512-byte receive FIFO. */
    for (unsigned batch = 0; batch < 12; ++batch) {
        for (unsigned i = 0; i < 64; ++i)
            next_wifi_write_tx(wifi, 'A');
        next_wifi_advance(wifi, ticks += 64 * 360, system_clock);
    }
    Sleep(50);
    next_wifi_advance(wifi, ticks += 1024 * 360, system_clock);
    CHECK((next_wifi_read_status(wifi) & 0x0D) == 0x0D);
    CHECK((next_wifi_read_status(wifi) & 0x04) == 0);
    for (unsigned i = 0; i < 512; ++i) {
        CHECK((next_wifi_read_status(wifi) & 0x01) != 0);
        (void)next_wifi_read_rx(wifi);
    }
    CHECK((next_wifi_read_status(wifi) & 0x01) == 0);

    struct sockaddr_in address = {0};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    peer = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    CHECK(peer != INVALID_SOCKET);
    CHECK(bind(peer, (const struct sockaddr *)&address, sizeof(address)) == 0);
    int address_length = sizeof(address);
    CHECK(getsockname(peer, (struct sockaddr *)&address, &address_length) == 0);
    closesocket(peer);
    peer = INVALID_SOCKET;

    CHECK(next_wifi_set_pi_listener(wifi, true, ntohs(address.sin_port)));
    peer = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    CHECK(peer != INVALID_SOCKET);
    const DWORD receive_timeout_ms = 1000;
    CHECK(setsockopt(peer, SOL_SOCKET, SO_RCVTIMEO, (const char *)&receive_timeout_ms,
                     sizeof(receive_timeout_ms)) == 0);
    CHECK(connect(peer, (const struct sockaddr *)&address, sizeof(address)) == 0);
    next_wifi_route_pi_uart(wifi, true);
    next_wifi_poll_pi(wifi);
    next_wifi_write_control(wifi, 0x40);
    next_wifi_write_frame(wifi, 0x18);
    next_wifi_write_prescaler(wifi, 0x81);
    next_wifi_write_prescaler(wifi, 112);
    CHECK(send(peer, "P", 1, 0) == 1);
    next_wifi_poll_pi(wifi);
    next_wifi_write_tx(wifi, 'Q');
    next_wifi_advance(wifi, ticks += 299, system_clock);
    CHECK((next_wifi_read_status(wifi) & 0x11) == 0);
    next_wifi_advance(wifi, ++ticks, system_clock);
    CHECK((next_wifi_read_status(wifi) & 0x11) == 0x11);
    CHECK(next_wifi_read_rx(wifi) == 'P');
    next_wifi_poll_pi(wifi);
    char response = 0;
    CHECK(recv(peer, &response, 1, 0) == 1);
    CHECK(response == 'Q');
    next_wifi_reset(wifi);
    CHECK(next_wifi_pi_listening(wifi));
    CHECK(next_wifi_set_pi_listener(wifi, false, 0));

cleanup:
    if (peer != INVALID_SOCKET)
        closesocket(peer);
    next_wifi_destroy(wifi);
    if (passed)
        puts("Next ESP and Pi UART FIFO, frame timing and loopback checks passed.");
    return passed ? 0 : 1;
}
