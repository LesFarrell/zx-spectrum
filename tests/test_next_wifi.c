#include <winsock2.h>
#include <windows.h>

#include <stdio.h>
#include <string.h>

#include "next_wifi.h"

static int failures;

static void expect_text(const char *name, const char *text, const char *needle)
{
    if (strstr(text, needle) == NULL) {
        fprintf(stderr, "FAIL: %s (missing %s in %s)\n", name, needle, text);
        ++failures;
    }
}

static size_t read_response(NextWifi *wifi, char *buffer, size_t capacity)
{
    size_t length = 0;
    DWORD deadline = GetTickCount() + 1000;
    buffer[0] = '\0';

    while (GetTickCount() < deadline && length + 1 < capacity) {
        while ((next_wifi_read_status(wifi) & 0x01) != 0 && length + 1 < capacity)
            buffer[length++] = (char)next_wifi_read_rx(wifi);
        buffer[length] = '\0';
        if (strstr(buffer, "OK\r\n") != NULL ||
            strstr(buffer, "ERROR\r\n") != NULL)
            break;
        Sleep(1);
    }
    buffer[length] = '\0';
    return length;
}

static void command(NextWifi *wifi, const char *text, char *response, size_t capacity)
{
    const char *cursor;
    for (cursor = text; *cursor != '\0'; ++cursor)
        next_wifi_write_tx(wifi, (unsigned char)*cursor);
    next_wifi_write_tx(wifi, '\r');
    next_wifi_write_tx(wifi, '\n');
    read_response(wifi, response, capacity);
}

static SOCKET connect_local(unsigned port)
{
    SOCKET socket_handle = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    struct sockaddr_in address;
    address.sin_family = AF_INET;
    address.sin_port = htons((u_short)port);
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (socket_handle == INVALID_SOCKET || connect(socket_handle,
            (struct sockaddr *)&address, sizeof(address)) == SOCKET_ERROR) {
        if (socket_handle != INVALID_SOCKET)
            closesocket(socket_handle);
        return INVALID_SOCKET;
    }
    return socket_handle;
}

int main(void)
{
    NextWifi *wifi = next_wifi_create();
    char response[4096];
    SOCKET client;
    char payload[64];
    int received;

    if (wifi == NULL) {
        fprintf(stderr, "FAIL: next_wifi_create\n");
        return 1;
    }
    next_wifi_set_enabled(wifi, true);

    command(wifi, "AT", response, sizeof(response));
    expect_text("AT", response, "OK");
    command(wifi, "ATE0", response, sizeof(response));
    expect_text("ATE0", response, "OK");
    command(wifi, "AT+CWMODE?", response, sizeof(response));
    expect_text("CWMODE", response, "+CWMODE:1");
    command(wifi, "AT+CIFSR", response, sizeof(response));
    expect_text("CIFSR", response, "127.0.0.1");

    command(wifi, "AT+UART_CUR=57600,7,2,1,0", response, sizeof(response));
    expect_text("UART set", response, "OK");
    command(wifi, "AT+UART_CUR?", response, sizeof(response));
    expect_text("UART current", response, "+UART_CUR:57600,7,2,1,0");
    command(wifi, "AT+UART_DEF?", response, sizeof(response));
    expect_text("UART default", response, "+UART_DEF:115200,8,1,0,0");
    command(wifi, "AT+UART_CUR=57600,9,1,0,0", response, sizeof(response));
    expect_text("UART rejects invalid framing", response, "ERROR");
    command(wifi, "AT+UART_DEF=38400,8,1,0,0", response, sizeof(response));
    expect_text("UART save", response, "OK");
    command(wifi, "AT+UART_CUR=9600,8,1,0,0", response, sizeof(response));
    command(wifi, "AT+RST", response, sizeof(response));
    command(wifi, "AT+UART_CUR?", response, sizeof(response));
    expect_text("UART reload", response, "+UART_CUR:38400,8,1,0,0");
    command(wifi, "AT+RESTORE", response, sizeof(response));
    command(wifi, "AT+UART_DEF?", response, sizeof(response));
    expect_text("UART factory reset", response, "+UART_DEF:115200,8,1,0,0");
    command(wifi, "ATE0", response, sizeof(response));
    command(wifi, "AT+CIPSSLSNI=\"localhost\"", response, sizeof(response));
    expect_text("TLS SNI", response, "OK");

    command(wifi, "AT+CIPMUX=1", response, sizeof(response));
    expect_text("CIPMUX", response, "OK");
    command(wifi, "AT+CIPSERVER=1,23456", response, sizeof(response));
    expect_text("CIPSERVER", response, "OK");
    client = connect_local(23456);
    if (client == INVALID_SOCKET) {
        fprintf(stderr, "FAIL: local TCP client connection\n");
        ++failures;
    } else {
        read_response(wifi, response, sizeof(response));
        expect_text("server CONNECT", response, "CONNECT");
        send(client, "hello", 5, 0);
        Sleep(20);
        read_response(wifi, response, sizeof(response));
        expect_text("server IPD", response, "+IPD");
        command(wifi, "AT+CIPSEND=0,5", response, sizeof(response));
        expect_text("CIPSEND prompt", response, ">") ;
        for (received = 0; received < 5; ++received)
            next_wifi_write_tx(wifi, (unsigned char)"world"[received]);
        read_response(wifi, response, sizeof(response));
        received = recv(client, payload, sizeof(payload) - 1, 0);
        if (received <= 0) {
            fprintf(stderr, "FAIL: TCP payload receive\n");
            ++failures;
        } else {
            payload[received] = '\0';
            expect_text("TCP payload", payload, "world");
        }
        closesocket(client);
    }
    command(wifi, "AT+CIPSERVER=0", response, sizeof(response));
    expect_text("CIPSERVER stop", response, "OK");

    next_wifi_set_enabled(wifi, false);
    next_wifi_write_tx(wifi, 'A');
    Sleep(10);
    if ((next_wifi_read_status(wifi) & 0x01) != 0) {
        fprintf(stderr, "FAIL: disabled Wi-Fi accepted TX\n");
        ++failures;
    }
    next_wifi_destroy(wifi);
    if (failures == 0)
        printf("All Next ESP8266 Wi-Fi checks passed.\n");
    return failures != 0;
}
