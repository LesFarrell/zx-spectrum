#include <winsock2.h>
#include <windows.h>

#include <stdio.h>
#include <string.h>

#include "next_wifi.h"

static int failures;

#define CHECK(condition) do { \
    if (!(condition)) { \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition); \
        ++failures; \
    } \
} while (0)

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

static void send_text(NextWifi *wifi, const char *text)
{
    while (*text != '\0')
        next_wifi_write_tx(wifi, (unsigned char)*text++);
}

static bool read_until(NextWifi *wifi, const char *needle, char *buffer,
                       size_t capacity, DWORD timeout_ms)
{
    size_t length = 0;
    DWORD deadline = GetTickCount() + timeout_ms;
    buffer[0] = '\0';
    while (GetTickCount() < deadline && length + 1 < capacity)
    {
        while ((next_wifi_read_status(wifi) & 0x01) != 0 && length + 1 < capacity)
            buffer[length++] = (char)next_wifi_read_rx(wifi);
        buffer[length] = '\0';
        if (strstr(buffer, needle) != NULL)
            return true;
        Sleep(1);
    }
    buffer[length] = '\0';
    return strstr(buffer, needle) != NULL;
}

static unsigned pick_free_udp_port(void)
{
    SOCKET probe = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    struct sockaddr_in address;
    int size = sizeof(address);
    unsigned port = 0;
    if (probe == INVALID_SOCKET)
        return 0;
    memset(&address, 0, sizeof(address));
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(probe, (struct sockaddr *)&address, sizeof(address)) == 0 &&
        getsockname(probe, (struct sockaddr *)&address, &size) == 0)
        port = ntohs(address.sin_port);
    closesocket(probe);
    return port;
}

static SOCKET accept_with_timeout(SOCKET listener, DWORD timeout_ms)
{
    DWORD deadline = GetTickCount() + timeout_ms;
    while (GetTickCount() < deadline)
    {
        fd_set ready;
        struct timeval wait = {0, 50000};
        FD_ZERO(&ready);
        FD_SET(listener, &ready);
        if (select(0, &ready, NULL, NULL, &wait) > 0)
        {
            SOCKET accepted = accept(listener, NULL, NULL);
            if (accepted != INVALID_SOCKET)
                return accepted;
        }
    }
    return INVALID_SOCKET;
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

#ifdef NEXT_WIFI_DNS_TEST
HANDLE next_wifi_test_started, next_wifi_test_completion, next_wifi_test_released;
volatile LONG next_wifi_test_released_count;

static DWORD WINAPI destroy_wifi(void *wifi)
{
    next_wifi_destroy(wifi);
    return 0;
}

static bool wait_for_released_lookups(LONG expected, DWORD timeout_ms)
{
    const ULONGLONG deadline = GetTickCount64() + timeout_ms;
    while (GetTickCount64() < deadline) {
        if (next_wifi_test_released_count >= expected)
            return true;
        Sleep(5);
    }
    return next_wifi_test_released_count >= expected;
}

static bool destroy_wifi_with_timeout(NextWifi *wifi)
{
    HANDLE thread = CreateThread(NULL, 0, destroy_wifi, wifi, 0, NULL);
    if (thread == NULL) {
        next_wifi_destroy(wifi);
        return true;
    }
    const DWORD joined = WaitForSingleObject(thread, 2000);
    if (joined == WAIT_OBJECT_0) {
        CloseHandle(thread);
        return true;
    }
    /* The destroy thread still owns the Wi-Fi instance; leave it alone. */
    return false;
}

static void start_pending_dns(NextWifi *wifi)
{
    ResetEvent(next_wifi_test_started);
    next_wifi_test_completion = NULL;
    next_wifi_set_enabled(wifi, true);
    send_text(wifi, "AT+CIPDOMAIN=\"pending.invalid\"\r\n");
}

static void test_delayed_dns_completion(void)
{
    NextWifi *wifi = next_wifi_create();
    next_wifi_test_started = CreateEventW(NULL, TRUE, FALSE, NULL);
    next_wifi_test_released = CreateEventW(NULL, TRUE, FALSE, NULL);
    next_wifi_test_released_count = 0;
    CHECK(wifi && next_wifi_test_started && next_wifi_test_released);
    if (wifi && next_wifi_test_started && next_wifi_test_released) {
        start_pending_dns(wifi);
        CHECK(WaitForSingleObject(next_wifi_test_started, 2000) == WAIT_OBJECT_0);
        const bool destroyed = destroy_wifi_with_timeout(wifi);
        wifi = NULL;
        CHECK(destroyed);
        if (destroyed) {
            CHECK(WaitForSingleObject(next_wifi_test_released, 0) == WAIT_TIMEOUT);
            CHECK(SetEvent(next_wifi_test_completion));
            CHECK(WaitForSingleObject(next_wifi_test_released, 2000) == WAIT_OBJECT_0);
            CHECK(wait_for_released_lookups(1, 2000));
            CHECK(next_wifi_test_released_count == 1);
        } else {
            /* The destroy thread may still signal the test event. */
            return;
        }
    }
    if (wifi) next_wifi_destroy(wifi);
    if (next_wifi_test_started) CloseHandle(next_wifi_test_started);
    if (next_wifi_test_released) CloseHandle(next_wifi_test_released);
    next_wifi_test_started = NULL;
    next_wifi_test_released = NULL;
}

static void test_dns_lookup_lifecycle(void)
{
    enum { PENDING_LOOKUPS = 8 };
    HANDLE completions[PENDING_LOOKUPS] = {0};
    next_wifi_test_started = CreateEventW(NULL, TRUE, FALSE, NULL);
    next_wifi_test_released = CreateEventW(NULL, TRUE, FALSE, NULL);
    next_wifi_test_released_count = 0;
    next_wifi_test_completion = NULL;
    CHECK(next_wifi_test_started && next_wifi_test_released);
    if (next_wifi_test_started && next_wifi_test_released) {
        bool set_up = true;
        for (unsigned i = 0; i < PENDING_LOOKUPS && set_up; ++i) {
            NextWifi *wifi = next_wifi_create();
            CHECK(wifi != NULL);
            if (wifi == NULL) {
                set_up = false;
                break;
            }
            start_pending_dns(wifi);
            const bool started = WaitForSingleObject(next_wifi_test_started, 2000) == WAIT_OBJECT_0;
            CHECK(started);
            completions[i] = next_wifi_test_completion;
            const bool destroyed = destroy_wifi_with_timeout(wifi);
            CHECK(destroyed);
            set_up = started && destroyed && completions[i] != NULL;
        }
        if (set_up) {
            /* All abandoned-lookup slots are occupied. */
            NextWifi *overflow = next_wifi_create();
            CHECK(overflow != NULL);
            if (overflow != NULL) {
                char response[4096];
                ResetEvent(next_wifi_test_started);
                next_wifi_test_completion = NULL;
                next_wifi_set_enabled(overflow, true);
                send_text(overflow, "AT+CIPDOMAIN=\"pending.invalid\"\r\n");
                read_response(overflow, response, sizeof(response));
                expect_text("DNS lookup cap", response, "ERROR");
                CHECK(next_wifi_test_completion == NULL);
                CHECK(WaitForSingleObject(next_wifi_test_started, 0) == WAIT_TIMEOUT);
                next_wifi_destroy(overflow);
            }
            for (unsigned i = 0; i < PENDING_LOOKUPS; ++i)
                CHECK(SetEvent(completions[i]));
            CHECK(wait_for_released_lookups(PENDING_LOOKUPS, 5000));
            CHECK(next_wifi_test_released_count == PENDING_LOOKUPS);

            /* Released slots allow later lookups again. */
            NextWifi *reused = next_wifi_create();
            CHECK(reused != NULL);
            if (reused != NULL) {
                start_pending_dns(reused);
                CHECK(WaitForSingleObject(next_wifi_test_started, 2000) == WAIT_OBJECT_0);
                const bool destroyed = destroy_wifi_with_timeout(reused);
                CHECK(destroyed);
                if (destroyed && next_wifi_test_completion != NULL) {
                    CHECK(SetEvent(next_wifi_test_completion));
                    CHECK(wait_for_released_lookups(PENDING_LOOKUPS + 1, 5000));
                }
            }
        }
    }
    if (next_wifi_test_started) CloseHandle(next_wifi_test_started);
    if (next_wifi_test_released) CloseHandle(next_wifi_test_released);
    next_wifi_test_started = NULL;
    next_wifi_test_released = NULL;
}
#endif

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

    /* Newer Wi-Fi/system commands. */
    command(wifi, "AT+CWSTATE?", response, sizeof(response));
    expect_text("CWSTATE", response, "+CWSTATE:2,\"HOST NETWORK\"");
    command(wifi, "AT+CWRECONNCFG=1,100", response, sizeof(response));
    expect_text("CWRECONNCFG set", response, "OK");
    command(wifi, "AT+CWRECONNCFG?", response, sizeof(response));
    expect_text("CWRECONNCFG", response, "+CWRECONNCFG:1,100");
    command(wifi, "AT+CWAPPROTO=7", response, sizeof(response));
    expect_text("CWAPPROTO set", response, "OK");
    command(wifi, "AT+CWAPPROTO?", response, sizeof(response));
    expect_text("CWAPPROTO", response, "+CWAPPROTO:7");
    command(wifi, "AT+CWSTAPROTO=5", response, sizeof(response));
    expect_text("CWSTAPROTO set", response, "OK");
    command(wifi, "AT+CWSTAPROTO?", response, sizeof(response));
    expect_text("CWSTAPROTO", response, "+CWSTAPROTO:5");
    command(wifi, "AT+CWDHCPS=1,60,\"192.168.4.10\",\"192.168.4.20\"", response, sizeof(response));
    expect_text("CWDHCPS set", response, "OK");
    command(wifi, "AT+CWDHCPS?", response, sizeof(response));
    expect_text("CWDHCPS lease", response, "+CWDHCPS:60");
    expect_text("CWDHCPS range", response, "192.168.4.10");
    command(wifi, "AT+CWDHCPS=0", response, sizeof(response));
    expect_text("CWDHCPS disable", response, "OK");
    command(wifi, "AT+CWQIF", response, sizeof(response));
    expect_text("CWQIF", response, "OK");
    command(wifi, "AT+CWMODE=0", response, sizeof(response));
    expect_text("CWMODE=0", response, "OK");
    command(wifi, "AT+CWSTATE?", response, sizeof(response));
    expect_text("CWSTATE null mode", response, "+CWSTATE:0");
    command(wifi, "AT+CWMODE=1", response, sizeof(response));
    expect_text("CWMODE=1", response, "OK");
    command(wifi, "AT+CWJAP", response, sizeof(response));
    expect_text("CWJAP execute", response, "WIFI CONNECTED");
    send_text(wifi, "AT+CWLAP\r\n");
    if (!read_until(wifi, "OK\r\n", response, sizeof(response), 6000))
        expect_text("CWLAP", response, "+CWLAP:");
    expect_text("CWLAP list", response, "+CWLAP:");
    command(wifi, "AT+SYSTIMESTAMP=1700000000", response, sizeof(response));
    expect_text("SYSTIMESTAMP set", response, "OK");
    command(wifi, "AT+SYSTIMESTAMP?", response, sizeof(response));
    expect_text("SYSTIMESTAMP", response, "+SYSTIMESTAMP:1700000000");
    command(wifi, "AT+SLEEPWKCFG=2,12,0", response, sizeof(response));
    expect_text("SLEEPWKCFG set", response, "OK");
    command(wifi, "AT+SLEEPWKCFG?", response, sizeof(response));
    expect_text("SLEEPWKCFG", response, "+SLEEPWKCFG:2,12,0");
    command(wifi, "AT+SYSREG=0,0x1000", response, sizeof(response));
    expect_text("SYSREG read", response, "+SYSREG:0");
    command(wifi, "AT+SYSREG=1,0x1000,255", response, sizeof(response));
    expect_text("SYSREG write", response, "OK");
    command(wifi, "AT+SYSLOG=1", response, sizeof(response));
    expect_text("SYSLOG set", response, "OK");
    command(wifi, "AT+FAKECMD", response, sizeof(response));
    expect_text("SYSLOG err code", response, "ERR CODE:0x01090000");
    command(wifi, "AT+SYSLOG=0", response, sizeof(response));
    expect_text("SYSLOG off", response, "OK");
    send_text(wifi, "AT+CMD?\r\n");
    if (!read_until(wifi, "OK\r\n", response, sizeof(response), 6000))
        expect_text("CMD list", response, "+CMD:");
    expect_text("CMD list", response, "+CIPSTART");
    expect_text("CMD sslconf", response, "AT+CIPSSLCCONF");

    /* SSL client configuration commands. */
    command(wifi, "AT+CIPSSLCCONF?", response, sizeof(response));
    expect_text("CIPSSLCCONF default", response, "+CIPSSLCCONF:0,2,0,0");
    command(wifi, "AT+CIPSSLCCONF=0", response, sizeof(response));
    expect_text("CIPSSLCCONF no-auth", response, "OK");
    command(wifi, "AT+CIPSSLCCONF?", response, sizeof(response));
    expect_text("CIPSSLCCONF stored", response, "+CIPSSLCCONF:0,0,0,0");
    command(wifi, "AT+CIPSSLCCONF=2", response, sizeof(response));
    expect_text("CIPSSLCCONF restore", response, "OK");
    command(wifi, "AT+CIPSSLCCN=\"testhost\"", response, sizeof(response));
    expect_text("CIPSSLCCN set", response, "OK");
    command(wifi, "AT+CIPSSLCCN?", response, sizeof(response));
    expect_text("CIPSSLCCN", response, "+CIPSSLCCN:0,\"testhost\"");
    command(wifi, "AT+CIPSSLCSNI=\"example.com\"", response, sizeof(response));
    expect_text("CIPSSLCSNI set", response, "OK");
    command(wifi, "AT+CIPSSLCSNI?", response, sizeof(response));
    expect_text("CIPSSLCSNI", response, "+CIPSSLCSNI:0,\"example.com\"");
    command(wifi, "AT+CIPSSLCALPN=1,\"http/1.1\"", response, sizeof(response));
    expect_text("CIPSSLCALPN set", response, "OK");
    command(wifi, "AT+CIPSSLCALPN?", response, sizeof(response));
    expect_text("CIPSSLCALPN", response, "+CIPSSLCALPN:0,\"http/1.1\"");
    command(wifi, "AT+CIPSSLCPSK=\"mypsk\",\"hint\"", response, sizeof(response));
    expect_text("CIPSSLCPSK set", response, "OK");
    command(wifi, "AT+CIPSSLCPSK?", response, sizeof(response));
    expect_text("CIPSSLCPSK", response, "+CIPSSLCPSK:0,\"mypsk\",\"hint\"");
    command(wifi, "AT+CIPSSLSIZE=1024", response, sizeof(response));
    expect_text("CIPSSLSIZE set", response, "OK");
    command(wifi, "AT+CIPSSLSIZE?", response, sizeof(response));
    expect_text("CIPSSLSIZE", response, "+CIPSSLSIZE:1024");
    command(wifi, "AT+CIPSSL?", response, sizeof(response));
    expect_text("CIPSSL query", response, "+CIPSSL:1");

    /* UDP: local port + peer-change mode 2, CIPSEND remote override,
       and CIPSENDEX \0 triggering / escapes. */
    {
        SOCKET server_a = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        SOCKET peer_b = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        struct sockaddr_in address;
        int address_size = sizeof(address);
        unsigned port_a = 0, port_b = 0, esp_port;
        char cmd[128];
        DWORD timeout;
        char received_data[32];

        CHECK(server_a != INVALID_SOCKET && peer_b != INVALID_SOCKET);
        memset(&address, 0, sizeof(address));
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        CHECK(bind(server_a, (struct sockaddr *)&address, sizeof(address)) == 0);
        CHECK(bind(peer_b, (struct sockaddr *)&address, sizeof(address)) == 0);
        CHECK(getsockname(server_a, (struct sockaddr *)&address, &address_size) == 0);
        port_a = ntohs(address.sin_port);
        address_size = sizeof(address);
        CHECK(getsockname(peer_b, (struct sockaddr *)&address, &address_size) == 0);
        port_b = ntohs(address.sin_port);
        esp_port = pick_free_udp_port();
        CHECK(esp_port != 0);

        snprintf(cmd, sizeof(cmd), "AT+CIPSTART=\"UDP\",\"127.0.0.1\",%u,%u,2", port_a, esp_port);
        command(wifi, cmd, response, sizeof(response));
        expect_text("UDP peer-change CONNECT", response, "CONNECT");
        expect_text("UDP peer-change OK", response, "OK");
        memset(&address, 0, sizeof(address));
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        address.sin_port = htons((u_short)esp_port);
        CHECK(sendto(peer_b, "hello-udp", 9, 0,
                     (struct sockaddr *)&address, sizeof(address)) == 9);
        if (!read_until(wifi, "+IPD,9:hello-udp", response, sizeof(response), 4000))
            expect_text("UDP peer-change IPD", response, "+IPD,9:hello-udp");
        command(wifi, "AT+CIPSEND=5", response, sizeof(response));
        expect_text("UDP send prompt", response, ">");
        send_text(wifi, "world");
        if (!read_until(wifi, "SEND OK", response, sizeof(response), 4000))
            expect_text("UDP send ok", response, "SEND OK");
        timeout = 2000;
        setsockopt(peer_b, SOL_SOCKET, SO_RCVTIMEO, (const char *)&timeout, sizeof(timeout));
        received = recv(peer_b, received_data, sizeof(received_data) - 1, 0);
        CHECK(received == 5 && memcmp(received_data, "world", 5) == 0);
        timeout = 300;
        setsockopt(server_a, SOL_SOCKET, SO_RCVTIMEO, (const char *)&timeout, sizeof(timeout));
        CHECK(recv(server_a, received_data, sizeof(received_data), 0) == SOCKET_ERROR);
        command(wifi, "AT+CIPCLOSE", response, sizeof(response));
        expect_text("UDP close", response, "OK");

        /* Fixed-mode UDP with a per-send remote override. */
        snprintf(cmd, sizeof(cmd), "AT+CIPSTART=\"UDP\",\"127.0.0.1\",%u", port_a);
        command(wifi, cmd, response, sizeof(response));
        expect_text("UDP fixed OK", response, "OK");
        snprintf(cmd, sizeof(cmd), "AT+CIPSEND=5,\"127.0.0.1\",%u", port_b);
        command(wifi, cmd, response, sizeof(response));
        expect_text("UDP override prompt", response, ">");
        send_text(wifi, "redir");
        if (!read_until(wifi, "SEND OK", response, sizeof(response), 4000))
            expect_text("UDP override ok", response, "SEND OK");
        timeout = 2000;
        setsockopt(peer_b, SOL_SOCKET, SO_RCVTIMEO, (const char *)&timeout, sizeof(timeout));
        received = recv(peer_b, received_data, sizeof(received_data) - 1, 0);
        CHECK(received == 5 && memcmp(received_data, "redir", 5) == 0);
        timeout = 300;
        setsockopt(server_a, SOL_SOCKET, SO_RCVTIMEO, (const char *)&timeout, sizeof(timeout));
        CHECK(recv(server_a, received_data, sizeof(received_data), 0) == SOCKET_ERROR);

        /* CIPSENDEX: \0 triggers an early send; \\0 is a literal. */
        command(wifi, "AT+CIPSENDEX=10", response, sizeof(response));
        expect_text("SENDEX prompt", response, ">");
        send_text(wifi, "ab\\0");
        if (!read_until(wifi, "SEND OK", response, sizeof(response), 4000))
            expect_text("SENDEX trigger", response, "SEND OK");
        timeout = 2000;
        setsockopt(server_a, SOL_SOCKET, SO_RCVTIMEO, (const char *)&timeout, sizeof(timeout));
        received = recv(server_a, received_data, sizeof(received_data) - 1, 0);
        CHECK(received == 2 && memcmp(received_data, "ab", 2) == 0);
        command(wifi, "AT+CIPSENDEX=10", response, sizeof(response));
        expect_text("SENDEX prompt 2", response, ">");
        send_text(wifi, "x\\\\0y\\0");
        if (!read_until(wifi, "SEND OK", response, sizeof(response), 4000))
            expect_text("SENDEX escape", response, "SEND OK");
        received = recv(server_a, received_data, sizeof(received_data) - 1, 0);
        CHECK(received == 4 && memcmp(received_data, "x\\0y", 4) == 0);
        command(wifi, "AT+CIPCLOSE", response, sizeof(response));
        expect_text("UDP close 2", response, "OK");
        closesocket(server_a);
        closesocket(peer_b);
    }

    /* Transparent passthrough: timed +++ exit vs fast pluses as data. */
    {
        SOCKET listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        SOCKET client_socket = INVALID_SOCKET;
        struct sockaddr_in address;
        int address_size = sizeof(address);
        unsigned port;
        char cmd[128];
        char received_data[32];
        DWORD timeout;

        CHECK(listener != INVALID_SOCKET);
        memset(&address, 0, sizeof(address));
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        CHECK(bind(listener, (struct sockaddr *)&address, sizeof(address)) == 0);
        CHECK(listen(listener, 1) == 0);
        CHECK(getsockname(listener, (struct sockaddr *)&address, &address_size) == 0);
        port = ntohs(address.sin_port);
        command(wifi, "AT+CIPMODE=1", response, sizeof(response));
        expect_text("CIPMODE=1", response, "OK");
        snprintf(cmd, sizeof(cmd), "AT+CIPSTART=\"TCP\",\"127.0.0.1\",%u", port);
        command(wifi, cmd, response, sizeof(response));
        expect_text("transparent connect", response, "CONNECT");
        client_socket = accept_with_timeout(listener, 4000);
        CHECK(client_socket != INVALID_SOCKET);
        timeout = 2000;
        setsockopt(client_socket, SOL_SOCKET, SO_RCVTIMEO,
                   (const char *)&timeout, sizeof(timeout));
        send_text(wifi, "AT+CIPSEND\r\n");
        if (!read_until(wifi, ">", response, sizeof(response), 4000))
            expect_text("transparent prompt", response, ">");
        send_text(wifi, "ping");
        received = 0;
        while (received < 4)
        {
            const int amount = recv(client_socket, received_data + received,
                                    sizeof(received_data) - (size_t)received, 0);
            if (amount <= 0)
                break;
            received += amount;
        }
        CHECK(received == 4 && memcmp(received_data, "ping", 4) == 0);
        /* Fast pluses right after data are ordinary data. */
        send_text(wifi, "+++still");
        received = 0;
        while (received < 8)
        {
            const int amount = recv(client_socket, received_data + received,
                                    sizeof(received_data) - (size_t)received, 0);
            if (amount <= 0)
                break;
            received += amount;
        }
        CHECK(received == 8 && memcmp(received_data, "+++still", 8) == 0);
        /* Properly guarded +++ exits passthrough. */
        Sleep(30);
        send_text(wifi, "+");
        Sleep(5);
        send_text(wifi, "+");
        Sleep(5);
        send_text(wifi, "+");
        if (!read_until(wifi, "OK\r\n", response, sizeof(response), 3000))
            expect_text("transparent exit", response, "OK");
        command(wifi, "AT+CIPMODE=0", response, sizeof(response));
        expect_text("CIPMODE=0", response, "OK");
        command(wifi, "AT+CIPCLOSE", response, sizeof(response));
        expect_text("transparent close", response, "OK");
        if (client_socket != INVALID_SOCKET)
            closesocket(client_socket);
        closesocket(listener);
    }

    /* SAVETRANSLINK: passthrough connection re-established after RST. */
    {
        SOCKET listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        SOCKET client_socket = INVALID_SOCKET;
        struct sockaddr_in address;
        int address_size = sizeof(address);
        unsigned port;
        char cmd[128];
        char received_data[32];
        received = 0;
        DWORD timeout;

        CHECK(listener != INVALID_SOCKET);
        memset(&address, 0, sizeof(address));
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        CHECK(bind(listener, (struct sockaddr *)&address, sizeof(address)) == 0);
        CHECK(listen(listener, 1) == 0);
        CHECK(getsockname(listener, (struct sockaddr *)&address, &address_size) == 0);
        port = ntohs(address.sin_port);
        snprintf(cmd, sizeof(cmd), "AT+SAVETRANSLINK=1,\"127.0.0.1\",%u,\"TCP\"", port);
        command(wifi, cmd, response, sizeof(response));
        expect_text("SAVETRANSLINK set", response, "OK");
        send_text(wifi, "AT+RST\r\n");
        if (!read_until(wifi, "ready", response, sizeof(response), 8000))
            expect_text("SAVETRANSLINK boot", response, "ready");
        client_socket = accept_with_timeout(listener, 4000);
        CHECK(client_socket != INVALID_SOCKET);
        timeout = 2000;
        if (client_socket != INVALID_SOCKET)
        {
            setsockopt(client_socket, SOL_SOCKET, SO_RCVTIMEO,
                       (const char *)&timeout, sizeof(timeout));
            send_text(wifi, "bootdata");
            while (received < 8)
            {
                const int amount = recv(client_socket, received_data + received,
                                        sizeof(received_data) - (size_t)received, 0);
                if (amount <= 0)
                    break;
                received += amount;
            }
            CHECK(received == 8 && memcmp(received_data, "bootdata", 8) == 0);
            Sleep(30);
            send_text(wifi, "+");
            Sleep(5);
            send_text(wifi, "+");
            Sleep(5);
            send_text(wifi, "+");
            if (!read_until(wifi, "OK\r\n", response, sizeof(response), 3000))
                expect_text("SAVETRANSLINK exit", response, "OK");
        }
        command(wifi, "AT+SAVETRANSLINK=0", response, sizeof(response));
        expect_text("SAVETRANSLINK clear", response, "OK");
        command(wifi, "AT+CIPCLOSE", response, sizeof(response));
        expect_text("SAVETRANSLINK close", response, "OK");
        if (client_socket != INVALID_SOCKET)
            closesocket(client_socket);
        send_text(wifi, "AT+RST\r\n");
        if (!read_until(wifi, "ready", response, sizeof(response), 8000))
            expect_text("SAVETRANSLINK reboot", response, "ready");
        CHECK(accept_with_timeout(listener, 300) == INVALID_SOCKET);
        closesocket(listener);
        command(wifi, "ATE0", response, sizeof(response));
        expect_text("ATE0 restore", response, "OK");
    }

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
#ifdef NEXT_WIFI_DNS_TEST
    test_delayed_dns_completion();
    test_dns_lookup_lifecycle();
#endif
    if (failures == 0)
        printf("All Next ESP8266 Wi-Fi checks passed.\n");
    return failures != 0;
}
