#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <iphlpapi.h>
#include <icmpapi.h>
#define SECURITY_WIN32
#include <security.h>
#include <winternl.h>
#define SCHANNEL_USE_BLACKLISTS
#include <schannel.h>

#include "next_wifi.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

enum {
    NEXT_WIFI_RX_CAPACITY = 512,
    NEXT_WIFI_WIRE_CAPACITY = 4096,
    NEXT_WIFI_TX_CAPACITY = 64,
    NEXT_WIFI_LINE_CAPACITY = 512,
    NEXT_WIFI_MAX_CONNECTIONS = 5,
    NEXT_WIFI_MAX_SEND = 65535,
    NEXT_WIFI_SOCKET_CHUNK = 192,
    NEXT_WIFI_PASSIVE_CAPACITY = 2048,
    NEXT_WIFI_IPD_HEADROOM = 64
};

enum { NEXT_WIFI_TLS_BUFFER = 32768 };

typedef struct NextWifiTls {
    CredHandle credentials;
    CtxtHandle context;
    SecPkgContext_StreamSizes sizes;
    uint8_t input[NEXT_WIFI_TLS_BUFFER];
    uint8_t output[NEXT_WIFI_TLS_BUFFER];
    uint8_t plain[NEXT_WIFI_TLS_BUFFER];
    size_t input_size;
    size_t plain_offset;
    size_t plain_size;
} NextWifiTls;

typedef struct NextWifiWire {
    uint8_t bytes[NEXT_WIFI_WIRE_CAPACITY];
    size_t read;
    size_t count;
} NextWifiWire;

typedef struct NextPiUart {
    SOCKET listener, peer;
    NextWifiWire from_host, to_host, rx, tx;
    uint64_t rx_phase, tx_phase;
    bool routed, rx_overflow;
    bool rx_low, cts_high, framing_error, error_pending;
    bool rx_after_error[NEXT_WIFI_RX_CAPACITY];
    uint64_t low_phase, bit_cost;
    unsigned rx_bit;
    uint8_t rx_byte;
    bool rx_bad;
} NextPiUart;

typedef struct NextWifiConnection {
    NextWifiTls *tls;
    SOCKET socket;
    bool active;
    bool udp;
    bool server;
    char type[4];
    char host[256];
    char peer_host[64];
    char tls_name[256];
    uint16_t remote_port;
    uint16_t local_port;
    uint64_t last_activity;
    uint8_t passive[NEXT_WIFI_PASSIVE_CAPACITY];
    size_t passive_length;
} NextWifiConnection;

struct NextWifi {
    CRITICAL_SECTION lock;
    HANDLE wake_event;
    HANDLE thread;
    HANDLE stop_event;
    bool enabled;
    bool reset_requested;
    bool esp_held;
    bool esp_bootloader;
    bool esp_redirected;
    uint8_t slip[44];
    size_t slip_size;
    bool slip_active, slip_escape;
    bool announce_ready;
    unsigned generation, worker_generation;
    bool framing_error, error_pending;
    bool rx_after_error[NEXT_WIFI_RX_CAPACITY];
    bool winsock_ready;

    uint8_t rx[NEXT_WIFI_RX_CAPACITY];
    size_t rx_read;
    size_t rx_write;
    size_t rx_count;
    uint8_t tx[NEXT_WIFI_TX_CAPACITY];
    size_t tx_read;
    size_t tx_write;
    size_t tx_count;
    bool rx_overflow;

    NextWifiWire from_esp;
    NextWifiWire to_esp;
    NextPiUart pi;
    bool uart_clocked;
    uint64_t uart_ticks;
    uint64_t rx_phase;
    uint64_t tx_phase;
    uint8_t uart_control;
    uint8_t uart_frame[2];
    uint32_t uart_prescaler[2];

    unsigned esp_uart[5];
    unsigned esp_uart_default[5];
    char tls_server_name[NEXT_WIFI_MAX_CONNECTIONS][256];

    bool worker_enabled;
    bool echo;
    bool multiplex;
    bool cipmode;
    bool cipdinfo;
    bool recv_mode;
    bool transparent;
    unsigned transparent_pluses;
    uint8_t wifi_mode;
    bool station_connected;
    char station_ssid[33];
    int station_channel;
    int station_rssi;
    char hostname[64];
    char ap_ssid[33];
    char ap_password[65];
    unsigned ap_channel;
    unsigned ap_encryption;
    unsigned ap_max_connections;
    unsigned ap_hidden;
    char station_ip[16];
    char station_gateway[16];
    char station_netmask[16];
    char ap_ip[16];
    char ap_gateway[16];
    char ap_netmask[16];
    char station_mac[18];
    char ap_mac[18];
    char dns_server[3][16];
    unsigned dns_count;
    unsigned sntp_enabled;
    int sntp_timezone;
    char sntp_server[3][64];
    unsigned dhcp_station;
    unsigned dhcp_ap;
    unsigned close_mode;
    unsigned reconnection_interval;
    bool mdns_enabled;
    char mdns_host[64];
    char mdns_server[64];
    unsigned mdns_port;
    bool wps_enabled;
    unsigned sysmsg;
    unsigned sysstore;
    unsigned autoconn;
    unsigned sleep_mode;
    unsigned rfpower;
    unsigned ipv6;
    unsigned check_seq;

    SOCKET listener;
    bool server_enabled;
    unsigned server_port;
    unsigned server_max_connections;
    uint32_t server_timeout;

    char line[NEXT_WIFI_LINE_CAPACITY];
    size_t line_length;
    bool line_pending;
    uint8_t *send_payload;
    size_t send_length;
    size_t send_received;
    int send_connection;
    NextWifiConnection connections[NEXT_WIFI_MAX_CONNECTIONS];
};

static void next_wifi_close_connection(NextWifiConnection *connection);
static void next_wifi_close_listener(NextWifi *wifi);
static void next_wifi_worker_reset(NextWifi *wifi);
static void next_wifi_queue_text(NextWifi *wifi, const char *text);
static void next_wifi_connection_notice(NextWifi *wifi, int id, const char *notice);
static void next_wifi_inject_ipd(NextWifi *wifi, int id,
                                 const NextWifiConnection *connection,
                                 const void *data, size_t size);

static void next_wifi_close_connection(NextWifiConnection *connection)
{
    if (connection->tls != NULL)
    {
        if (SecIsValidHandle(&connection->tls->context))
            DeleteSecurityContext(&connection->tls->context);
        if (SecIsValidHandle(&connection->tls->credentials))
            FreeCredentialsHandle(&connection->tls->credentials);
        free(connection->tls);
    }
    if (connection->socket != INVALID_SOCKET)
    {
        closesocket(connection->socket);
    }
    memset(connection, 0, sizeof(*connection));
    connection->socket = INVALID_SOCKET;
}

static void next_wifi_close_all(NextWifi *wifi)
{
    for (unsigned i = 0; i < NEXT_WIFI_MAX_CONNECTIONS; ++i)
    {
        next_wifi_close_connection(&wifi->connections[i]);
    }
}

static void next_wifi_close_listener(NextWifi *wifi)
{
    if (wifi->listener != INVALID_SOCKET)
    {
        closesocket(wifi->listener);
    }
    wifi->listener = INVALID_SOCKET;
    wifi->server_enabled = false;
    wifi->server_port = 0;
}

static void next_wifi_worker_reset(NextWifi *wifi)
{
    next_wifi_close_all(wifi);
    next_wifi_close_listener(wifi);
    free(wifi->send_payload);
    wifi->send_payload = NULL;
    wifi->send_length = 0;
    wifi->send_received = 0;
    wifi->send_connection = 0;
    wifi->line_length = 0;
    wifi->line_pending = false;
    EnterCriticalSection(&wifi->lock);
    memcpy(wifi->esp_uart, wifi->esp_uart_default, sizeof(wifi->esp_uart));
    LeaveCriticalSection(&wifi->lock);
    memset(wifi->tls_server_name, 0, sizeof(wifi->tls_server_name));
    wifi->echo = true;
    wifi->multiplex = false;
    wifi->cipmode = false;
    wifi->cipdinfo = false;
    wifi->recv_mode = false;
    wifi->transparent = false;
    wifi->transparent_pluses = 0;
    wifi->wifi_mode = 1;
    wifi->station_connected = true;
    snprintf(wifi->station_ssid, sizeof(wifi->station_ssid), "%s",
             "HOST NETWORK");
    wifi->station_channel = 1;
    wifi->station_rssi = -30;
    snprintf(wifi->hostname, sizeof(wifi->hostname), "%s", "espressif");
    snprintf(wifi->ap_ssid, sizeof(wifi->ap_ssid), "%s", "HOST NETWORK");
    snprintf(wifi->ap_password, sizeof(wifi->ap_password), "%s", "");
    wifi->ap_channel = 1;
    wifi->ap_encryption = 0;
    wifi->ap_max_connections = 4;
    wifi->ap_hidden = 0;
    snprintf(wifi->station_ip, sizeof(wifi->station_ip), "%s", "127.0.0.1");
    snprintf(wifi->station_gateway, sizeof(wifi->station_gateway), "%s",
             "192.168.1.1");
    snprintf(wifi->station_netmask, sizeof(wifi->station_netmask), "%s",
             "255.255.255.0");
    snprintf(wifi->ap_ip, sizeof(wifi->ap_ip), "%s", "192.168.4.1");
    snprintf(wifi->ap_gateway, sizeof(wifi->ap_gateway), "%s", "192.168.4.1");
    snprintf(wifi->ap_netmask, sizeof(wifi->ap_netmask), "%s",
             "255.255.255.0");
    snprintf(wifi->station_mac, sizeof(wifi->station_mac), "%s",
             "00:00:00:00:00:00");
    snprintf(wifi->ap_mac, sizeof(wifi->ap_mac), "%s", "02:00:00:00:00:00");
    snprintf(wifi->dns_server[0], sizeof(wifi->dns_server[0]), "%s",
             "8.8.8.8");
    wifi->dns_count = 1;
    wifi->sntp_enabled = 0;
    wifi->sntp_timezone = 0;
    snprintf(wifi->sntp_server[0], sizeof(wifi->sntp_server[0]), "%s",
             "pool.ntp.org");
    wifi->dhcp_station = 1;
    wifi->dhcp_ap = 0;
    wifi->close_mode = 0;
    wifi->reconnection_interval = 0;
    wifi->mdns_enabled = false;
    snprintf(wifi->mdns_host, sizeof(wifi->mdns_host), "%s", "espressif");
    snprintf(wifi->mdns_server, sizeof(wifi->mdns_server), "%s", "local");
    wifi->mdns_port = 80;
    wifi->wps_enabled = false;
    wifi->sysmsg = 0;
    wifi->sysstore = 0;
    wifi->autoconn = 0;
    wifi->sleep_mode = 0;
    wifi->rfpower = 40;
    wifi->ipv6 = 0;
    wifi->check_seq = 0;
    wifi->server_max_connections = NEXT_WIFI_MAX_CONNECTIONS;
    wifi->server_timeout = 180;
}

static size_t next_wifi_rx_free(NextWifi *wifi)
{
    size_t free_space;
    EnterCriticalSection(&wifi->lock);
    free_space = wifi->uart_clocked ? NEXT_WIFI_WIRE_CAPACITY - wifi->from_esp.count :
                                    NEXT_WIFI_RX_CAPACITY - wifi->rx_count;
    LeaveCriticalSection(&wifi->lock);
    return free_space;
}

static void next_wifi_wire_push(NextWifiWire *queue, uint8_t byte)
{
    queue->bytes[(queue->read + queue->count) % NEXT_WIFI_WIRE_CAPACITY] = byte;
    ++queue->count;
}

static uint8_t next_wifi_wire_pop(NextWifiWire *queue)
{
    const uint8_t byte = queue->bytes[queue->read];
    queue->read = (queue->read + 1) % NEXT_WIFI_WIRE_CAPACITY;
    --queue->count;
    return byte;
}

static void next_wifi_queue_bytes(NextWifi *wifi, const void *data, size_t size)
{
    const uint8_t *bytes = (const uint8_t *)data;
    size_t queued = 0;
    EnterCriticalSection(&wifi->lock);
    if (!wifi->enabled || wifi->esp_held || wifi->esp_bootloader ||
        wifi->generation != wifi->worker_generation)
    {
        LeaveCriticalSection(&wifi->lock);
        return;
    }
    if (wifi->uart_clocked)
    {
        while (queued < size && wifi->from_esp.count < NEXT_WIFI_WIRE_CAPACITY)
            next_wifi_wire_push(&wifi->from_esp, bytes[queued++]);
    }
    else while (queued < size && wifi->rx_count < NEXT_WIFI_RX_CAPACITY)
    {
        wifi->rx_after_error[wifi->rx_write] = false;
        wifi->rx[wifi->rx_write] = bytes[queued++];
        wifi->rx_write = (wifi->rx_write + 1) % NEXT_WIFI_RX_CAPACITY;
        ++wifi->rx_count;
    }
    if (queued < size)
        wifi->rx_overflow = wifi->error_pending = true;
    LeaveCriticalSection(&wifi->lock);
}

static void next_wifi_queue_text(NextWifi *wifi, const char *text)
{
    next_wifi_queue_bytes(wifi, text, strlen(text));
}

static bool next_wifi_starts_with(const char *text, const char *prefix)
{
    return strncmp(text, prefix, strlen(prefix)) == 0;
}

static const char *next_wifi_trim_quotes(const char *text)
{
    while (*text == ' ' || *text == '\t')
        ++text;
    if (*text == '"')
        ++text;
    return text;
}

static void next_wifi_copy_unquoted(char *destination, size_t size,
                                   const char *text)
{
    size_t length = 0;
    while (text[length] != '\0' && text[length] != '"' &&
           text[length] != ',' && length + 1 < size)
    {
        destination[length] = text[length];
        ++length;
    }
    while (length > 0 &&
           (destination[length - 1] == ' ' || destination[length - 1] == '\t'))
    {
        --length;
    }
    destination[length] = '\0';
}

static bool next_wifi_parse_uint(const char *text, unsigned *value)
{
    char *end = NULL;
    unsigned long parsed;
    if (text == NULL)
        return false;
    while (*text == ' ' || *text == '\t')
        ++text;
    if (*text < '0' || *text > '9')
        return false;
    parsed = strtoul(text, &end, 10);
    if (end == text)
        return false;
    while (*end == ' ' || *end == '\t')
        ++end;
    if (*end != '\0')
        return false;
    *value = (unsigned)parsed;
    return true;
}

static void next_wifi_connection_notice(NextWifi *wifi, int id,
                                        const char *notice)
{
    char response[48];
    if (wifi->multiplex)
    {
        snprintf(response, sizeof(response), "%d,%s\r\n", id, notice);
    }
    else
    {
        snprintf(response, sizeof(response), "%s\r\n", notice);
    }
    next_wifi_queue_text(wifi, response);
}

static bool next_wifi_stopping(const NextWifi *wifi)
{
    return WaitForSingleObject(wifi->stop_event, 0) == WAIT_OBJECT_0;
}

static ADDRINFOEXW *next_wifi_lookup(NextWifi *wifi, const char *host,
                                    const wchar_t *service, const ADDRINFOEXW *hints)
{
    wchar_t name[256];
    ADDRINFOEXW *addresses = NULL;
    OVERLAPPED request = {0};
    HANDLE query = NULL;
    if (!MultiByteToWideChar(CP_ACP, 0, host, -1, name, _countof(name)) ||
        next_wifi_stopping(wifi))
        return NULL;

    request.hEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (request.hEvent == NULL)
        return NULL;

    int result = GetAddrInfoExW(name, service, NS_ALL, NULL, hints, &addresses,
                                NULL, &request, NULL, &query);
    if (result == WSA_IO_PENDING)
    {
        HANDLE events[] = {wifi->stop_event, request.hEvent};
        if (WaitForMultipleObjects(_countof(events), events, FALSE, 5000) != WAIT_OBJECT_0 + 1)
        {
            GetAddrInfoExCancel(&query);
            WaitForSingleObject(request.hEvent, INFINITE);
        }
        result = GetAddrInfoExOverlappedResult(&request);
    }
    CloseHandle(request.hEvent);
    if (result != 0 || next_wifi_stopping(wifi))
    {
        if (addresses != NULL)
            FreeAddrInfoExW(addresses);
        return NULL;
    }
    return addresses;
}

static bool next_wifi_wait_for_socket(NextWifi *wifi, SOCKET socket, bool write_ready)
{
    const uint64_t deadline = GetTickCount64() + 5000;
    while (!next_wifi_stopping(wifi) && GetTickCount64() < deadline)
    {
        fd_set ready_set;
        fd_set error_set;
        struct timeval timeout = {0, 20000};
        FD_ZERO(&ready_set);
        FD_ZERO(&error_set);
        FD_SET(socket, &ready_set);
        FD_SET(socket, &error_set);
        const int result = select(0, write_ready ? NULL : &ready_set,
                                  write_ready ? &ready_set : NULL, &error_set, &timeout);
        if (result != 0)
            return result > 0 && !FD_ISSET(socket, &error_set) && !next_wifi_stopping(wifi);
    }
    return false;
}

static bool next_wifi_send_raw(NextWifi *wifi, SOCKET socket,
                                  const uint8_t *data, size_t size)
{
    size_t sent = 0;
    while (sent < size && !next_wifi_stopping(wifi))
    {
        const int amount = send(socket, (const char *)data + sent,
                                (int)(size - sent), 0);
        if (amount > 0)
        {
            sent += (size_t)amount;
            continue;
        }
        if (amount == SOCKET_ERROR && WSAGetLastError() == WSAEWOULDBLOCK &&
            next_wifi_wait_for_socket(wifi, socket, true))
        {
            continue;
        }
        return false;
    }
    return sent == size;
}

static void next_wifi_tls_keep_extra(NextWifiTls *tls, size_t extra)
{
    memmove(tls->input, tls->input + tls->input_size - extra, extra);
    tls->input_size = extra;
}

#ifdef NEXT_WIFI_TLS_TEST
extern bool next_wifi_test_custom_trust(void);
extern bool next_wifi_test_verify_peer(CtxtHandle *context, const char *host);
#endif

static bool next_wifi_tls_handshake(NextWifi *wifi, NextWifiConnection *connection, const char *host)
{
    NextWifiTls *tls = connection->tls;
    const uint64_t deadline = GetTickCount64() + 10000;
    bool receive = false;

    while (!next_wifi_stopping(wifi) && GetTickCount64() < deadline)
    {
        if (receive)
        {
            if (tls->input_size == sizeof(tls->input) ||
                !next_wifi_wait_for_socket(wifi, connection->socket, false))
                return false;
            const int received = recv(connection->socket, (char *)tls->input + tls->input_size,
                                      (int)(sizeof(tls->input) - tls->input_size), 0);
            if (received <= 0)
                return false;
            tls->input_size += (size_t)received;
        }
        SecBuffer incoming[] = {
            {(ULONG)tls->input_size, SECBUFFER_TOKEN, tls->input},
            {0, SECBUFFER_EMPTY, NULL}
        };
        SecBufferDesc input = {SECBUFFER_VERSION, 2, incoming};
        SecBuffer outgoing = {0, SECBUFFER_TOKEN, NULL};
        SecBufferDesc output = {SECBUFFER_VERSION, 1, &outgoing};
        ULONG attributes;
        const bool initial = !SecIsValidHandle(&tls->context);
        ULONG requested = ISC_REQ_SEQUENCE_DETECT | ISC_REQ_REPLAY_DETECT |
                          ISC_REQ_CONFIDENTIALITY | ISC_REQ_ALLOCATE_MEMORY |
                          ISC_REQ_STREAM | ISC_REQ_USE_SUPPLIED_CREDS |
                          ISC_REQ_EXTENDED_ERROR;
#ifdef NEXT_WIFI_TLS_TEST
        if (next_wifi_test_custom_trust())
            requested |= ISC_REQ_MANUAL_CRED_VALIDATION;
#endif
        const SECURITY_STATUS status = InitializeSecurityContextA(
            &tls->credentials, initial ? NULL : &tls->context, (char *)host,
            requested,
            0, SECURITY_NATIVE_DREP, initial ? NULL : &input, 0, &tls->context,
            &output, &attributes, NULL);
        bool sent = true;
        if (outgoing.pvBuffer != NULL)
        {
            sent = next_wifi_send_raw(wifi, connection->socket, outgoing.pvBuffer, outgoing.cbBuffer);
            FreeContextBuffer(outgoing.pvBuffer);
        }
        if (!sent)
            return false;
        if (status == SEC_E_INCOMPLETE_MESSAGE)
        {
            receive = true;
            continue;
        }
        if (status != SEC_E_OK && status != SEC_I_CONTINUE_NEEDED)
            return false;
        next_wifi_tls_keep_extra(tls, incoming[1].BufferType == SECBUFFER_EXTRA ?
                                      incoming[1].cbBuffer : 0);
        if (status == SEC_E_OK)
        {
#ifdef NEXT_WIFI_TLS_TEST
            if (next_wifi_test_custom_trust() && !next_wifi_test_verify_peer(&tls->context, host))
                return false;
#endif
            return QueryContextAttributesA(&tls->context, SECPKG_ATTR_STREAM_SIZES,
                                           &tls->sizes) == SEC_E_OK &&
                   tls->sizes.cbMaximumMessage != 0 &&
                   (size_t)tls->sizes.cbHeader + tls->sizes.cbMaximumMessage +
                       tls->sizes.cbTrailer <= sizeof(tls->output);
        }
        receive = tls->input_size == 0;
    }
    return false;
}

static bool next_wifi_start_tls(NextWifi *wifi, NextWifiConnection *connection, const char *host)
{
    SCH_CREDENTIALS settings = {0};
    NextWifiTls *tls = calloc(1, sizeof(*tls));
    if (tls == NULL)
        return false;
    connection->tls = tls;
    SecInvalidateHandle(&tls->credentials);
    SecInvalidateHandle(&tls->context);
    settings.dwVersion = SCH_CREDENTIALS_VERSION;
    settings.dwFlags = SCH_CRED_AUTO_CRED_VALIDATION | SCH_CRED_NO_DEFAULT_CREDS;
#ifdef NEXT_WIFI_TLS_TEST
    if (next_wifi_test_custom_trust())
        settings.dwFlags = SCH_CRED_MANUAL_CRED_VALIDATION | SCH_CRED_NO_DEFAULT_CREDS;
#endif
    return AcquireCredentialsHandleA(NULL, UNISP_NAME_A, SECPKG_CRED_OUTBOUND,
                                     NULL, &settings, NULL, NULL,
                                     &tls->credentials, NULL) == SEC_E_OK &&
           next_wifi_tls_handshake(wifi, connection, host);
}

static void next_wifi_update_peer(NextWifiConnection *connection)
{
    struct sockaddr_storage address;
    int address_size = sizeof(address);
    char host[64];
    char service[16];

    connection->peer_host[0] = '\0';
    if (getpeername(connection->socket, (struct sockaddr *)&address,
                    &address_size) == 0)
    {
        if (getnameinfo((struct sockaddr *)&address, (socklen_t)address_size,
                        host, (DWORD)sizeof(host), service,
                        (DWORD)sizeof(service),
                        NI_NUMERICHOST | NI_NUMERICSERV) == 0)
        {
            snprintf(connection->peer_host, sizeof(connection->peer_host),
                     "%s", host);
            connection->remote_port = (uint16_t)strtoul(service, NULL, 10);
        }
    }

    address_size = sizeof(address);
    if (getsockname(connection->socket, (struct sockaddr *)&address,
                    &address_size) == 0)
    {
        if (address.ss_family == AF_INET)
        {
            connection->local_port =
                ntohs(((struct sockaddr_in *)&address)->sin_port);
        }
        else if (address.ss_family == AF_INET6)
        {
            connection->local_port =
                ntohs(((struct sockaddr_in6 *)&address)->sin6_port);
        }
    }
}

static bool next_wifi_open_connection(
    NextWifi *wifi,
    int id,
    const char *type,
    const char *host,
    unsigned port)
{
    ADDRINFOEXW hints;
    ADDRINFOEXW *addresses = NULL;
    ADDRINFOEXW *address;
    wchar_t service[16];
    SOCKET connected_socket = INVALID_SOCKET;
    const bool udp = strcmp(type, "UDP") == 0;
    const bool tls = strcmp(type, "SSL") == 0;

    if (!wifi->winsock_ready || id < 0 || id >= NEXT_WIFI_MAX_CONNECTIONS ||
        host[0] == '\0' || port == 0 || port > 65535 ||
        (!udp && !tls && strcmp(type, "TCP") != 0))
    {
        return false;
    }

    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = udp ? SOCK_DGRAM : SOCK_STREAM;
    hints.ai_protocol = udp ? IPPROTO_UDP : IPPROTO_TCP;
    swprintf(service, _countof(service), L"%u", port);
    addresses = next_wifi_lookup(wifi, host, service, &hints);
    if (addresses == NULL)
        return false;

    for (address = addresses; address != NULL && !next_wifi_stopping(wifi); address = address->ai_next)
    {
        u_long nonblocking = 1;
        int result;
        int socket_error = 0;
        int socket_error_size = sizeof(socket_error);

        connected_socket = socket(address->ai_family, address->ai_socktype,
                                  address->ai_protocol);
        if (connected_socket == INVALID_SOCKET)
            continue;
        ioctlsocket(connected_socket, FIONBIO, &nonblocking);
        result = connect(connected_socket, address->ai_addr,
                         (int)address->ai_addrlen);
        if (result == 0 ||
            (WSAGetLastError() == WSAEWOULDBLOCK &&
             next_wifi_wait_for_socket(wifi, connected_socket, true) &&
             getsockopt(connected_socket, SOL_SOCKET, SO_ERROR,
                        (char *)&socket_error,
                        &socket_error_size) == 0 && socket_error == 0))
        {
            break;
        }
        closesocket(connected_socket);
        connected_socket = INVALID_SOCKET;
    }
    FreeAddrInfoExW(addresses);
    if (connected_socket == INVALID_SOCKET)
        return false;

    next_wifi_close_connection(&wifi->connections[id]);
    wifi->connections[id].socket = connected_socket;
    const char *tls_name = wifi->tls_server_name[id][0] != '\0' ?
                           wifi->tls_server_name[id] : host;
    if (tls && !next_wifi_start_tls(wifi, &wifi->connections[id], tls_name))
    {
        next_wifi_close_connection(&wifi->connections[id]);
        return false;
    }
    wifi->connections[id].active = true;
    wifi->connections[id].udp = udp;
    if (tls)
        snprintf(wifi->connections[id].tls_name, sizeof(wifi->connections[id].tls_name),
                 "%s", tls_name);
    snprintf(wifi->connections[id].type,
             sizeof(wifi->connections[id].type), "%s", type);
    snprintf(wifi->connections[id].host,
             sizeof(wifi->connections[id].host), "%s", host);
    wifi->connections[id].remote_port = (uint16_t)port;
    wifi->connections[id].last_activity = GetTickCount64();
    next_wifi_update_peer(&wifi->connections[id]);
    return true;
}

static bool next_wifi_open_listener(NextWifi *wifi, unsigned port)
{
    struct sockaddr_in address;
    u_long nonblocking = 1;
    int reuse = 1;
    SOCKET listener;

    if (!wifi->winsock_ready || port == 0 || port > 65535)
        return false;

    listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (listener == INVALID_SOCKET)
        return false;
    setsockopt(listener, SOL_SOCKET, SO_REUSEADDR, (const char *)&reuse,
               sizeof(reuse));
    memset(&address, 0, sizeof(address));
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_ANY);
    address.sin_port = htons((uint16_t)port);
    if (bind(listener, (struct sockaddr *)&address, sizeof(address)) != 0 ||
        listen(listener, SOMAXCONN) != 0)
    {
        closesocket(listener);
        return false;
    }
    ioctlsocket(listener, FIONBIO, &nonblocking);

    next_wifi_close_listener(wifi);
    wifi->listener = listener;
    wifi->server_enabled = true;
    wifi->server_port = port;
    return true;
}

static bool next_wifi_send_socket(NextWifi *wifi, NextWifiConnection *connection,
                                  const uint8_t *data, size_t size)
{
    NextWifiTls *tls = connection->tls;
    if (tls == NULL)
        return next_wifi_send_raw(wifi, connection->socket, data, size);

    while (size != 0)
    {
        const size_t chunk = size > tls->sizes.cbMaximumMessage ?
                             tls->sizes.cbMaximumMessage : size;
        uint8_t *payload = tls->output + tls->sizes.cbHeader;
        SecBuffer parts[] = {
            {tls->sizes.cbHeader, SECBUFFER_STREAM_HEADER, tls->output},
            {(ULONG)chunk, SECBUFFER_DATA, payload},
            {tls->sizes.cbTrailer, SECBUFFER_STREAM_TRAILER, payload + chunk},
            {0, SECBUFFER_EMPTY, NULL}
        };
        SecBufferDesc message = {SECBUFFER_VERSION, 4, parts};

        memcpy(payload, data, chunk);
        if (EncryptMessage(&tls->context, 0, &message, 0) != SEC_E_OK ||
            !next_wifi_send_raw(wifi, connection->socket, tls->output,
                                parts[0].cbBuffer + parts[1].cbBuffer + parts[2].cbBuffer))
            return false;
        data += chunk;
        size -= chunk;
    }
    return true;
}

/* Like recv(), including WSAEWOULDBLOCK while a TLS record is incomplete. */
static int next_wifi_recv_socket(NextWifi *wifi, NextWifiConnection *connection, uint8_t *data, size_t size)
{
    NextWifiTls *tls = connection->tls;
    if (tls == NULL)
        return recv(connection->socket, (char *)data, (int)size, 0);

    while (tls->plain_size == 0)
    {
        if (tls->input_size != 0)
        {
            SecBuffer parts[] = {
                {(ULONG)tls->input_size, SECBUFFER_DATA, tls->input},
                {0, SECBUFFER_EMPTY, NULL},
                {0, SECBUFFER_EMPTY, NULL},
                {0, SECBUFFER_EMPTY, NULL}
            };
            SecBufferDesc message = {SECBUFFER_VERSION, 4, parts};
            const SECURITY_STATUS status = DecryptMessage(&tls->context, &message, 0, NULL);
            if (status == SEC_I_CONTEXT_EXPIRED)
                return 0;
            if (status == SEC_E_OK || status == SEC_I_RENEGOTIATE)
            {
                size_t extra = 0;
                for (unsigned i = 0; i < 4; ++i)
                {
                    if (parts[i].BufferType == SECBUFFER_DATA && parts[i].cbBuffer != 0)
                    {
                        tls->plain_size = parts[i].cbBuffer;
                        tls->plain_offset = 0;
                        memcpy(tls->plain, parts[i].pvBuffer, tls->plain_size);
                    }
                    else if (parts[i].BufferType == SECBUFFER_EXTRA)
                        extra = parts[i].cbBuffer;
                }
                next_wifi_tls_keep_extra(tls, extra);
                if (status == SEC_I_RENEGOTIATE &&
                    !next_wifi_tls_handshake(wifi, connection, connection->tls_name))
                    return 0;
                continue;
            }
            if (status != SEC_E_INCOMPLETE_MESSAGE)
                return 0;
        }
        if (tls->input_size == sizeof(tls->input))
            return 0;
        const int received = recv(connection->socket, (char *)tls->input + tls->input_size,
                                  (int)(sizeof(tls->input) - tls->input_size), 0);
        if (received <= 0)
            return received;
        tls->input_size += (size_t)received;
    }

    const size_t count = size < tls->plain_size ? size : tls->plain_size;
    memcpy(data, tls->plain + tls->plain_offset, count);
    tls->plain_offset += count;
    tls->plain_size -= count;
    return (int)count;
}

static bool next_wifi_send_bytes(NextWifi *wifi, int id, const void *data,
                                 size_t size)
{
    NextWifiConnection *connection = &wifi->connections[id];
    if (!connection->active)
        return false;
    if (next_wifi_send_socket(wifi, connection, (const uint8_t *)data, size))
    {
        connection->last_activity = GetTickCount64();
        return true;
    }
    next_wifi_close_connection(connection);
    next_wifi_connection_notice(wifi, id, "CLOSED");
    return false;
}

static void next_wifi_format_ipd(NextWifi *wifi, int id,
                                 const NextWifiConnection *connection,
                                 size_t length, char *buffer, size_t size)
{
    if (wifi->multiplex)
    {
        if (wifi->cipdinfo && connection != NULL)
        {
            snprintf(buffer, size, "+IPD,%d,%u,\"%s\",%u:", id,
                     (unsigned)length, connection->peer_host,
                     connection->remote_port);
        }
        else
        {
            snprintf(buffer, size, "+IPD,%d,%u:", id, (unsigned)length);
        }
    }
    else
    {
        if (wifi->cipdinfo && connection != NULL)
        {
            snprintf(buffer, size, "+IPD,%u,\"%s\",%u:", (unsigned)length,
                     connection->peer_host, connection->remote_port);
        }
        else
        {
            snprintf(buffer, size, "+IPD,%u:", (unsigned)length);
        }
    }
}

static void next_wifi_inject_ipd(NextWifi *wifi, int id,
                                 const NextWifiConnection *connection,
                                 const void *data, size_t size)
{
    char header[NEXT_WIFI_IPD_HEADROOM];
    next_wifi_format_ipd(wifi, id, connection, size, header, sizeof(header));
    next_wifi_queue_text(wifi, header);
    next_wifi_queue_bytes(wifi, data, size);
}

static size_t next_wifi_deliver_passive(NextWifi *wifi, int id)
{
    NextWifiConnection *connection = &wifi->connections[id];
    char header[NEXT_WIFI_IPD_HEADROOM];
    size_t free_space;
    size_t deliver;
    size_t header_size;

    if (!connection->active || connection->passive_length == 0)
        return 0;
    free_space = next_wifi_rx_free(wifi);
    if (free_space <= NEXT_WIFI_IPD_HEADROOM)
        return 0;
    deliver = connection->passive_length;
    if (deliver > free_space - NEXT_WIFI_IPD_HEADROOM)
        deliver = free_space - NEXT_WIFI_IPD_HEADROOM;
    next_wifi_format_ipd(wifi, id, connection, deliver, header,
                         sizeof(header));
    header_size = strlen(header);
    if (header_size + deliver > free_space)
    {
        deliver = free_space > header_size ? free_space - header_size : 0;
        if (deliver == 0)
            return 0;
        next_wifi_format_ipd(wifi, id, connection, deliver, header,
                             sizeof(header));
    }
    next_wifi_queue_text(wifi, header);
    next_wifi_queue_bytes(wifi, connection->passive, deliver);
    memmove(connection->passive, connection->passive + deliver,
            connection->passive_length - deliver);
    connection->passive_length -= deliver;
    return deliver;
}

static void next_wifi_finish_send(NextWifi *wifi)
{
    NextWifiConnection *connection = NULL;
    bool sent = false;
    if (wifi->send_connection >= 0 &&
        wifi->send_connection < NEXT_WIFI_MAX_CONNECTIONS)
    {
        connection = &wifi->connections[wifi->send_connection];
    }
    if (connection != NULL && connection->active)
    {
        sent = next_wifi_send_socket(wifi, connection, wifi->send_payload,
                                     wifi->send_length);
    }
    free(wifi->send_payload);
    wifi->send_payload = NULL;
    wifi->send_length = 0;
    wifi->send_received = 0;
    next_wifi_queue_text(wifi, sent ? "\r\nSEND OK\r\n" : "\r\nSEND FAIL\r\n");
    if (!sent && connection != NULL)
    {
        next_wifi_close_connection(connection);
        next_wifi_connection_notice(wifi, wifi->send_connection, "CLOSED");
    }
}

static bool next_wifi_parse_cipstart(
    const char *arguments,
    bool multiplex,
    int *id,
    char *type,
    size_t type_size,
    char *host,
    size_t host_size,
    unsigned *port)
{
    int parsed_id = 0;
    char parsed_type[8];
    char parsed_host[256];
    unsigned parsed_port;
    int fields;

    if (multiplex)
    {
        fields = sscanf(arguments, "%d,\"%7[^\"]\",\"%255[^\"]\",%u",
                        &parsed_id, parsed_type, parsed_host, &parsed_port);
        if (fields != 4)
            return false;
    }
    else
    {
        fields = sscanf(arguments, "\"%7[^\"]\",\"%255[^\"]\",%u",
                        parsed_type, parsed_host, &parsed_port);
        if (fields != 3)
            return false;
    }
    for (char *p = parsed_type; *p != '\0'; ++p)
        *p = (char)toupper((unsigned char)*p);
    *id = parsed_id;
    *port = parsed_port;
    snprintf(type, type_size, "%s", parsed_type);
    snprintf(host, host_size, "%s", parsed_host);
    return true;
}

static void next_wifi_begin_send(NextWifi *wifi, const char *arguments)
{
    int id = 0;
    unsigned length = 0;
    int fields;
    if (wifi->multiplex)
    {
        fields = sscanf(arguments, "%d,%u", &id, &length);
        if (fields != 2)
            length = 0;
    }
    else if (sscanf(arguments, "%u", &length) != 1)
    {
        length = 0;
    }
    if (id < 0 || id >= NEXT_WIFI_MAX_CONNECTIONS || length == 0 ||
        length > NEXT_WIFI_MAX_SEND || !wifi->connections[id].active)
    {
        next_wifi_queue_text(wifi, "ERROR\r\n");
        return;
    }
    wifi->send_payload = (uint8_t *)malloc(length);
    if (wifi->send_payload == NULL)
    {
        next_wifi_queue_text(wifi, "ERROR\r\n");
        return;
    }
    wifi->send_length = length;
    wifi->send_received = 0;
    wifi->send_connection = id;
    next_wifi_queue_text(wifi, "OK\r\n>");
}

static void next_wifi_begin_transparent(NextWifi *wifi)
{
    if (wifi->multiplex || !wifi->connections[0].active)
    {
        next_wifi_queue_text(wifi, "ERROR\r\n");
        return;
    }
    wifi->transparent = true;
    wifi->transparent_pluses = 0;
    next_wifi_queue_text(wifi, "OK\r\n>");
}

static void next_wifi_flush_pluses(NextWifi *wifi)
{
    uint8_t pluses[3];
    size_t count = wifi->transparent_pluses;
    if (count == 0)
        return;
    memset(pluses, '+', count);
    wifi->transparent_pluses = 0;
    next_wifi_send_bytes(wifi, 0, pluses, count);
}

static void next_wifi_process_transparent(NextWifi *wifi, uint8_t value)
{
    if (!wifi->connections[0].active)
    {
        wifi->transparent = false;
        wifi->transparent_pluses = 0;
        next_wifi_queue_text(wifi, "\r\nCLOSED\r\n");
        return;
    }
    if (value == '+')
    {
        if (wifi->transparent_pluses < 3)
            ++wifi->transparent_pluses;
        if (wifi->transparent_pluses == 3)
        {
            wifi->transparent_pluses = 0;
            wifi->transparent = false;
            next_wifi_queue_text(wifi, "OK\r\n");
        }
        return;
    }
    if (wifi->transparent_pluses != 0)
        next_wifi_flush_pluses(wifi);
    if (!wifi->transparent)
        return;
    if (!next_wifi_send_bytes(wifi, 0, &value, 1))
    {
        wifi->transparent = false;
        wifi->transparent_pluses = 0;
    }
}

static void next_wifi_report_status(NextWifi *wifi)
{
    char response[384];
    int status;
    if (!wifi->station_connected)
    {
        status = 5;
    }
    else
    {
        bool any_active = false;
        for (unsigned i = 0; i < NEXT_WIFI_MAX_CONNECTIONS; ++i)
            any_active = any_active || wifi->connections[i].active;
        status = any_active ? 3 : 2;
    }
    snprintf(response, sizeof(response), "STATUS:%d\r\n", status);
    next_wifi_queue_text(wifi, response);
    for (unsigned i = 0; i < NEXT_WIFI_MAX_CONNECTIONS; ++i)
    {
        const NextWifiConnection *connection = &wifi->connections[i];
        const char *host;
        if (!connection->active)
            continue;
        host = connection->peer_host[0] != '\0' ? connection->peer_host
                                               : connection->host;
        snprintf(response, sizeof(response),
                 "+CIPSTATUS:%u,\"%s\",\"%s\",%u,%u,%d\r\n",
                 i, connection->type, host, connection->remote_port,
                 connection->local_port, connection->server ? 1 : 0);
        next_wifi_queue_text(wifi, response);
    }
    next_wifi_queue_text(wifi, "OK\r\n");
}

static bool next_wifi_resolve_host(NextWifi *wifi, const char *host, char *address,
                                   size_t address_size)
{
    ADDRINFOEXW hints;
    ADDRINFOEXW *addresses = NULL;
    bool resolved = false;

    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    addresses = next_wifi_lookup(wifi, host, NULL, &hints);
    if (addresses != NULL)
    {
        resolved = getnameinfo(addresses->ai_addr,
                               (socklen_t)addresses->ai_addrlen, address,
                               (DWORD)address_size, NULL, 0,
                               NI_NUMERICHOST) == 0;
    }
    if (addresses != NULL)
        FreeAddrInfoExW(addresses);
    return resolved;
}

static const char *next_wifi_next_token(const char *text, char *destination,
                                        size_t size)
{
    size_t length = 0;
    while (*text == ' ' || *text == '\t' || *text == ',')
        ++text;
    if (*text == '"')
    {
        ++text;
        while (*text != '\0' && *text != '"' && length + 1 < size)
            destination[length++] = *text++;
        if (*text == '"')
            ++text;
        while (*text != '\0' && *text != ',')
            ++text;
        if (*text == ',')
            ++text;
    }
    else
    {
        while (*text != '\0' && *text != ',' && length + 1 < size)
            destination[length++] = *text++;
        while (length > 0 &&
               (destination[length - 1] == ' ' ||
                destination[length - 1] == '\t'))
        {
            --length;
        }
        if (*text == ',')
            ++text;
    }
    destination[length] = '\0';
    return text;
}

static bool next_wifi_parse_timezone(const char *text, int *minutes)
{
    bool negative = false;
    unsigned value = 0;
    unsigned hours;
    unsigned extra;
    while (*text == ' ' || *text == '\t')
        ++text;
    if (*text == '+')
        ++text;
    else if (*text == '-')
    {
        negative = true;
        ++text;
    }
    if (*text < '0' || *text > '9')
        return false;
    while (*text >= '0' && *text <= '9')
        value = value * 10 + (unsigned)(*text++ - '0');
    if (value > 1400)
        return false;
    if (value >= 100)
    {
        hours = value / 100;
        extra = value % 100;
    }
    else
    {
        hours = value;
        extra = 0;
    }
    if (hours > 14 || extra > 59)
        return false;
    *minutes = (int)(hours * 60 + extra);
    if (negative)
        *minutes = -*minutes;
    return true;
}

static int next_wifi_ping_host(NextWifi *wifi, const char *host, unsigned timeout_ms)
{
    ADDRINFOEXW hints;
    ADDRINFOEXW *addresses = NULL;
    struct sockaddr_in target;
    char request[32];
    uint8_t reply[sizeof(ICMP_ECHO_REPLY) + sizeof(request) + 8];
    HANDLE icmp;
    DWORD result;
    int rtt = -1;

    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    addresses = next_wifi_lookup(wifi, host, NULL, &hints);
    if (addresses == NULL)
    {
        return -1;
    }
    memcpy(&target, addresses->ai_addr, sizeof(target));
    FreeAddrInfoExW(addresses);

    icmp = IcmpCreateFile();
    if (icmp == INVALID_HANDLE_VALUE)
        return -1;
    memset(request, 'a', sizeof(request));
    result = IcmpSendEcho(icmp, target.sin_addr.s_addr, request,
                          sizeof(request), NULL, reply, sizeof(reply),
                          timeout_ms);
    if (result != 0)
    {
        const ICMP_ECHO_REPLY *echo = (const ICMP_ECHO_REPLY *)reply;
        if (echo->Status == IP_SUCCESS)
            rtt = (int)echo->RoundTripTime;
    }
    IcmpCloseHandle(icmp);
    return rtt;
}

static void next_wifi_format_timezone(int minutes, char *buffer, size_t size)
{
    const int absolute = minutes < 0 ? -minutes : minutes;
    const char *sign = minutes < 0 ? "-" : "";
    if (absolute % 60 == 0)
        snprintf(buffer, size, "%s%d", sign, absolute / 60);
    else
        snprintf(buffer, size, "%s%02d%02d", sign, absolute / 60,
                 absolute % 60);
}

static void next_wifi_format_sntp_time(const NextWifi *wifi, char *buffer,
                                       size_t size)
{
    time_t now = time(NULL) + (time_t)wifi->sntp_timezone * 60;
    struct tm value;
    if (gmtime_s(&value, &now) != 0 ||
        strftime(buffer, size, "%a %b %d %H:%M:%S %Y", &value) == 0)
    {
        snprintf(buffer, size, "%s", "");
    }
}

static bool next_wifi_handle_system_command(NextWifi *wifi,
                                            const char *command)
{
    if (strcmp(command, "AT") == 0)
    {
        next_wifi_queue_text(wifi, "OK\r\n");
        return true;
    }
    if (strcmp(command, "ATE0") == 0 || strcmp(command, "ATE1") == 0)
    {
        wifi->echo = command[3] == '1';
        next_wifi_queue_text(wifi, "OK\r\n");
        return true;
    }
    if (strcmp(command, "AT+RST") == 0 ||
        strcmp(command, "AT+RESTORE") == 0)
    {
        if (strcmp(command, "AT+RESTORE") == 0)
        {
            const unsigned serial[] = {115200, 8, 1, 0, 0};
            memcpy(wifi->esp_uart_default, serial, sizeof(serial));
        }
        next_wifi_worker_reset(wifi);
        next_wifi_queue_text(wifi, "OK\r\n\r\nready\r\n");
        return true;
    }
    if (strcmp(command, "AT+GMR") == 0)
    {
        next_wifi_queue_text(
            wifi,
            "AT version:1.7.4.0-emulated\r\n"
            "SDK version:host-winsock\r\nOK\r\n");
        return true;
    }
    if (strcmp(command, "AT+UART?") == 0 ||
        strcmp(command, "AT+UART_CUR?") == 0 ||
        strcmp(command, "AT+UART_DEF?") == 0)
    {
        const bool defaults = strcmp(command, "AT+UART_DEF?") == 0;
        const unsigned *values = defaults ? wifi->esp_uart_default : wifi->esp_uart;
        const char *label = defaults ? "UART_DEF" :
            strcmp(command, "AT+UART_CUR?") == 0 ? "UART_CUR" : "UART";
        char response[80];
        snprintf(response, sizeof(response), "+%s:%u,%u,%u,%u,%u\r\nOK\r\n",
                 label, values[0], values[1], values[2], values[3], values[4]);
        next_wifi_queue_text(wifi, response);
        return true;
    }
    if (next_wifi_starts_with(command, "AT+UART=") ||
        next_wifi_starts_with(command, "AT+UART_CUR=") ||
        next_wifi_starts_with(command, "AT+UART_DEF="))
    {
        unsigned values[5];
        char excess;
        if (sscanf(strchr(command, '=') + 1, "%u,%u,%u,%u,%u %c",
                   &values[0], &values[1], &values[2], &values[3], &values[4], &excess) != 5 ||
            values[0] < 80 || values[0] > 5000000 || values[1] < 5 || values[1] > 8 ||
            values[2] < 1 || values[2] > 3 || values[3] > 2 || values[4] > 3)
        {
            next_wifi_queue_text(wifi, "ERROR\r\n");
            return true;
        }
        EnterCriticalSection(&wifi->lock);
        memcpy(wifi->esp_uart, values, sizeof(values));
        if (!next_wifi_starts_with(command, "AT+UART_CUR="))
            memcpy(wifi->esp_uart_default, values, sizeof(values));
        LeaveCriticalSection(&wifi->lock);
        next_wifi_queue_text(wifi, "OK\r\n");
        return true;
    }
    if (strcmp(command, "AT+SYSRAM?") == 0)
    {
        next_wifi_queue_text(wifi, "+SYSRAM:81920,81920\r\nOK\r\n");
        return true;
    }
    if (strcmp(command, "AT+SLEEP?") == 0)
    {
        char response[32];
        snprintf(response, sizeof(response), "+SLEEP:%u\r\nOK\r\n",
                 wifi->sleep_mode);
        next_wifi_queue_text(wifi, response);
        return true;
    }
    if (strcmp(command, "AT+RFPOWER?") == 0)
    {
        char response[32];
        snprintf(response, sizeof(response), "+RFPOWER:%u\r\nOK\r\n",
                 wifi->rfpower);
        next_wifi_queue_text(wifi, response);
        return true;
    }
    if (strcmp(command, "AT+CWAUTOCONN?") == 0)
    {
        char response[32];
        snprintf(response, sizeof(response), "+CWAUTOCONN:%u\r\nOK\r\n",
                 wifi->autoconn);
        next_wifi_queue_text(wifi, response);
        return true;
    }
    if (strcmp(command, "AT+CIPV6?") == 0)
    {
        char response[32];
        snprintf(response, sizeof(response), "+CIPV6:%u\r\nOK\r\n",
                 wifi->ipv6);
        next_wifi_queue_text(wifi, response);
        return true;
    }
    if (strcmp(command, "AT+SYSMSG?") == 0)
    {
        char response[32];
        snprintf(response, sizeof(response), "+SYSMSG:%u\r\nOK\r\n",
                 wifi->sysmsg);
        next_wifi_queue_text(wifi, response);
        return true;
    }
    if (strcmp(command, "AT+SYSSTORE?") == 0)
    {
        char response[32];
        snprintf(response, sizeof(response), "+SYSSTORE:%u\r\nOK\r\n",
                 wifi->sysstore);
        next_wifi_queue_text(wifi, response);
        return true;
    }
    if (strcmp(command, "AT+CWHOSTNAME?") == 0)
    {
        char response[96];
        snprintf(response, sizeof(response), "+CWHOSTNAME:%s\r\nOK\r\n",
                 wifi->hostname);
        next_wifi_queue_text(wifi, response);
        return true;
    }
    if (next_wifi_starts_with(command, "AT+CWHOSTNAME="))
    {
        char name[64];
        next_wifi_next_token(command + strlen("AT+CWHOSTNAME="), name,
                             sizeof(name));
        if (name[0] != '\0')
        {
            snprintf(wifi->hostname, sizeof(wifi->hostname), "%s", name);
            next_wifi_queue_text(wifi, "OK\r\n");
        }
        else
        {
            next_wifi_queue_text(wifi, "ERROR\r\n");
        }
        return true;
    }
    if (next_wifi_starts_with(command, "AT+PING="))
    {
        char host[256];
        char response[64];
        int rtt;
        next_wifi_next_token(command + strlen("AT+PING="), host, sizeof(host));
        rtt = host[0] != '\0' ? next_wifi_ping_host(wifi, host, 5000) : -1;
        if (rtt >= 0)
        {
            snprintf(response, sizeof(response), "+PING:%d\r\nOK\r\n", rtt);
            next_wifi_queue_text(wifi, response);
        }
        else
        {
            next_wifi_queue_text(wifi, "+PING:TIMEOUT\r\nERROR\r\n");
        }
        return true;
    }
    if (strcmp(command, "AT+PING=?") == 0)
    {
        next_wifi_queue_text(wifi, "+PING:(host)\r\nOK\r\n");
        return true;
    }
    if (next_wifi_starts_with(command, "AT+GSLP="))
    {
        unsigned duration;
        if (next_wifi_parse_uint(command + strlen("AT+GSLP="), &duration))
            next_wifi_queue_text(wifi, "OK\r\n");
        else
            next_wifi_queue_text(wifi, "ERROR\r\n");
        return true;
    }
    if (strcmp(command, "AT+CIUPDATE") == 0)
    {
        next_wifi_queue_text(wifi, "ERROR\r\n");
        return true;
    }
    if (strcmp(command, "AT+CIUPDATE?") == 0)
    {
        next_wifi_queue_text(wifi, "+CIPUPDATE:0\r\nOK\r\n");
        return true;
    }
    if (next_wifi_starts_with(command, "AT+SYSMSG=") ||
        next_wifi_starts_with(command, "AT+SYSSTORE=") ||
        next_wifi_starts_with(command, "AT+SLEEP=") ||
        next_wifi_starts_with(command, "AT+RFPOWER=") ||
        next_wifi_starts_with(command, "AT+CWAUTOCONN=") ||
        next_wifi_starts_with(command, "AT+SYSCFG=") ||
        next_wifi_starts_with(command, "AT+CIPV6=") ||
        next_wifi_starts_with(command, "AT+CIOBAUD=") ||
        strcmp(command, "AT&F") == 0 ||
        strcmp(command, "AT&W") == 0 ||
        strcmp(command, "AT&R") == 0)
    {
        const char *value = strchr(command, '=');
        unsigned parsed;
        if (value != NULL && next_wifi_parse_uint(value + 1, &parsed))
        {
            if (next_wifi_starts_with(command, "AT+SYSMSG="))
                wifi->sysmsg = parsed;
            else if (next_wifi_starts_with(command, "AT+SYSSTORE="))
                wifi->sysstore = parsed;
            else if (next_wifi_starts_with(command, "AT+SLEEP="))
                wifi->sleep_mode = parsed;
            else if (next_wifi_starts_with(command, "AT+RFPOWER="))
                wifi->rfpower = parsed;
            else if (next_wifi_starts_with(command, "AT+CWAUTOCONN="))
                wifi->autoconn = parsed;
            else if (next_wifi_starts_with(command, "AT+CIPV6="))
                wifi->ipv6 = parsed;
        }
        else if (value != NULL &&
                 !next_wifi_starts_with(command, "AT+SYSSTORE=") &&
                 !next_wifi_starts_with(command, "AT+SYSCFG="))
        {
            next_wifi_queue_text(wifi, "ERROR\r\n");
            return true;
        }
        next_wifi_queue_text(wifi, "OK\r\n");
        return true;
    }
    if (strcmp(command, "AT+ADC?") == 0 ||
        strcmp(command, "AT+SYSADC?") == 0)
    {
        next_wifi_queue_text(wifi, "+ADC:0\r\nOK\r\n");
        return true;
    }
    if (strcmp(command, "AT+RFVDD?") == 0)
    {
        next_wifi_queue_text(wifi, "+RFVDD:0\r\nOK\r\n");
        return true;
    }
    if (strcmp(command, "AT+CMD?") == 0 ||
        strcmp(command, "AT+SYSMFG?") == 0)
    {
        next_wifi_queue_text(wifi, "OK\r\n");
        return true;
    }
    if (next_wifi_starts_with(command, "AT+SYSIOSETCFG=") ||
        next_wifi_starts_with(command, "AT+SYSCFG="))
    {
        next_wifi_queue_text(wifi, "OK\r\n");
        return true;
    }
    if (next_wifi_starts_with(command, "AT+SYSGPIO"))
    {
        if (strcmp(command, "AT+SYSGPIOREAD=13") == 0)
            next_wifi_queue_text(wifi, "+SYSGPIOREAD:0\r\nOK\r\n");
        else
            next_wifi_queue_text(wifi, "OK\r\n");
        return true;
    }
    if (strcmp(command, "AT+SYSIOSETCFG=?") == 0 ||
        strcmp(command, "AT+SYSIOGETCFG") == 0)
    {
        next_wifi_queue_text(wifi, "OK\r\n");
        return true;
    }
    return false;
}

static bool next_wifi_handle_wifi_command(NextWifi *wifi,
                                          const char *command)
{
    const bool read_mode = strcmp(command, "AT+CWMODE?") == 0 ||
                           strcmp(command, "AT+CWMODE_CUR?") == 0 ||
                           strcmp(command, "AT+CWMODE_DEF?") == 0;
    if (read_mode)
    {
        char response[32];
        snprintf(response, sizeof(response), "+CWMODE:%u\r\nOK\r\n",
                 wifi->wifi_mode);
        next_wifi_queue_text(wifi, response);
        return true;
    }
    if (strcmp(command, "AT+CWMODE=?") == 0 ||
        strcmp(command, "AT+CWMODE_CUR=?") == 0 ||
        strcmp(command, "AT+CWMODE_DEF=?") == 0)
    {
        next_wifi_queue_text(wifi, "+CWMODE:(1-3)\r\nOK\r\n");
        return true;
    }
    if (next_wifi_starts_with(command, "AT+CWMODE=") ||
        next_wifi_starts_with(command, "AT+CWMODE_CUR=") ||
        next_wifi_starts_with(command, "AT+CWMODE_DEF="))
    {
        unsigned mode;
        const char *arguments = strchr(command, '=') + 1;
        if (next_wifi_parse_uint(arguments, &mode) && mode >= 1 && mode <= 3)
        {
            wifi->wifi_mode = (uint8_t)mode;
            next_wifi_queue_text(wifi, "OK\r\n");
        }
        else
        {
            next_wifi_queue_text(wifi, "ERROR\r\n");
        }
        return true;
    }
    if (strcmp(command, "AT+CWJAP?") == 0 ||
        strcmp(command, "AT+CWJAP_CUR?") == 0 ||
        strcmp(command, "AT+CWJAP_DEF?") == 0)
    {
        char response[160];
        if (!wifi->station_connected)
        {
            next_wifi_queue_text(wifi, "No AP\r\n");
            return true;
        }
        snprintf(response, sizeof(response),
                 "+CWJAP:\"%s\",\"%s\",%d,%d\r\nOK\r\n",
                 wifi->station_ssid, wifi->station_mac,
                 wifi->station_channel, wifi->station_rssi);
        next_wifi_queue_text(wifi, response);
        return true;
    }
    if (strcmp(command, "AT+CWJAP=?") == 0 ||
        strcmp(command, "AT+CWJAP_CUR=?") == 0 ||
        strcmp(command, "AT+CWJAP_DEF=?") == 0)
    {
        next_wifi_queue_text(wifi, "+CWJAP:(SSID,password)\r\nOK\r\n");
        return true;
    }
    if (next_wifi_starts_with(command, "AT+CWJAP=") ||
        next_wifi_starts_with(command, "AT+CWJAP_CUR=") ||
        next_wifi_starts_with(command, "AT+CWJAP_DEF="))
    {
        const char *arguments = strchr(command, '=') + 1;
        const char *ssid = next_wifi_trim_quotes(arguments);
        next_wifi_copy_unquoted(wifi->station_ssid,
                                sizeof(wifi->station_ssid), ssid);
        if (wifi->station_ssid[0] == '\0')
            snprintf(wifi->station_ssid, sizeof(wifi->station_ssid), "%s",
                     "HOST NETWORK");
        wifi->station_connected = true;
        next_wifi_queue_text(
            wifi, "WIFI CONNECTED\r\nWIFI GOT IP\r\n\r\nOK\r\n");
        return true;
    }
    if (strcmp(command, "AT+CWQAP") == 0)
    {
        wifi->station_connected = false;
        next_wifi_queue_text(wifi, "WIFI DISCONNECT\r\nOK\r\n");
        return true;
    }
    if (strcmp(command, "AT+CWLAP") == 0 ||
        next_wifi_starts_with(command, "AT+CWLAP="))
    {
        next_wifi_queue_text(
            wifi,
            "+CWLAP:(3,\"HOST NETWORK\",-30,\"00:00:00:00:00:00\",1)\r\n"
            "+CWLAP:(2,\"HOST GUEST\",-58,\"02:00:00:00:00:01\",6)\r\nOK\r\n");
        return true;
    }
    if (next_wifi_starts_with(command, "AT+CWLAPOPT="))
    {
        next_wifi_queue_text(wifi, "OK\r\n");
        return true;
    }
    if (strcmp(command, "AT+CWLIF") == 0)
    {
        if (wifi->station_connected)
        {
            char response[96];
            snprintf(response, sizeof(response), "+CWLIF:%s,%s\r\nOK\r\n",
                     wifi->station_ip, wifi->station_mac);
            next_wifi_queue_text(wifi, response);
        }
        else
        {
            next_wifi_queue_text(wifi, "OK\r\n");
        }
        return true;
    }
    if (strcmp(command, "AT+CIFSR") == 0)
    {
        char response[192];
        if (!wifi->station_connected && (wifi->wifi_mode & 1) != 0)
        {
            next_wifi_queue_text(wifi, "ERROR\r\n");
            return true;
        }
        if (wifi->station_connected)
        {
            snprintf(response, sizeof(response),
                     "+CIFSR:STAIP,\"%s\"\r\n"
                     "+CIFSR:STAMAC,\"%s\"\r\n",
                     wifi->station_ip, wifi->station_mac);
            next_wifi_queue_text(wifi, response);
        }
        if ((wifi->wifi_mode & 2) != 0)
        {
            snprintf(response, sizeof(response),
                     "+CIFSR:APIP,\"%s\"\r\n"
                     "+CIFSR:APMAC,\"%s\"\r\n",
                     wifi->ap_ip, wifi->ap_mac);
            next_wifi_queue_text(wifi, response);
        }
        next_wifi_queue_text(wifi, "OK\r\n");
        return true;
    }
    if (strcmp(command, "AT+CIPSTA?") == 0 ||
        strcmp(command, "AT+CIPSTA_CUR?") == 0 ||
        strcmp(command, "AT+CIPSTA_DEF?") == 0)
    {
        char response[224];
        snprintf(response, sizeof(response),
                 "+CIPSTA:ip:\"%s\"\r\n"
                 "+CIPSTA:gateway:\"%s\"\r\n"
                 "+CIPSTA:netmask:\"%s\"\r\nOK\r\n",
                 wifi->station_connected ? wifi->station_ip : "0.0.0.0",
                 wifi->station_gateway, wifi->station_netmask);
        next_wifi_queue_text(wifi, response);
        return true;
    }
    if (strcmp(command, "AT+CIPSTA=?") == 0 ||
        strcmp(command, "AT+CIPSTA_CUR=?") == 0 ||
        strcmp(command, "AT+CIPSTA_DEF=?") == 0)
    {
        next_wifi_queue_text(wifi,
                             "+CIPSTA:(ip,gateway,netmask)\r\nOK\r\n");
        return true;
    }
    if (next_wifi_starts_with(command, "AT+CIPSTA=") ||
        next_wifi_starts_with(command, "AT+CIPSTA_CUR=") ||
        next_wifi_starts_with(command, "AT+CIPSTA_DEF="))
    {
        const char *cursor = strchr(command, '=') + 1;
        char ip[16];
        char gateway[16];
        char netmask[16];
        cursor = next_wifi_next_token(cursor, ip, sizeof(ip));
        cursor = next_wifi_next_token(cursor, gateway, sizeof(gateway));
        next_wifi_next_token(cursor, netmask, sizeof(netmask));
        if (ip[0] != '\0' && gateway[0] != '\0' && netmask[0] != '\0')
        {
            snprintf(wifi->station_ip, sizeof(wifi->station_ip), "%s", ip);
            snprintf(wifi->station_gateway, sizeof(wifi->station_gateway),
                     "%s", gateway);
            snprintf(wifi->station_netmask, sizeof(wifi->station_netmask),
                     "%s", netmask);
            next_wifi_queue_text(wifi, "OK\r\n");
        }
        else
        {
            next_wifi_queue_text(wifi, "ERROR\r\n");
        }
        return true;
    }
    if (strcmp(command, "AT+CIPAP?") == 0 ||
        strcmp(command, "AT+CIPAP_CUR?") == 0 ||
        strcmp(command, "AT+CIPAP_DEF?") == 0)
    {
        char response[224];
        snprintf(response, sizeof(response),
                 "+CIPAP:ip:\"%s\"\r\n"
                 "+CIPAP:gateway:\"%s\"\r\n"
                 "+CIPAP:netmask:\"%s\"\r\nOK\r\n",
                 wifi->ap_ip, wifi->ap_gateway, wifi->ap_netmask);
        next_wifi_queue_text(wifi, response);
        return true;
    }
    if (strcmp(command, "AT+CIPAP=?") == 0 ||
        strcmp(command, "AT+CIPAP_CUR=?") == 0 ||
        strcmp(command, "AT+CIPAP_DEF=?") == 0)
    {
        next_wifi_queue_text(wifi, "+CIPAP:(ip,gateway,netmask)\r\nOK\r\n");
        return true;
    }
    if (next_wifi_starts_with(command, "AT+CIPAP=") ||
        next_wifi_starts_with(command, "AT+CIPAP_CUR=") ||
        next_wifi_starts_with(command, "AT+CIPAP_DEF="))
    {
        const char *cursor = strchr(command, '=') + 1;
        char ip[16];
        char gateway[16];
        char netmask[16];
        cursor = next_wifi_next_token(cursor, ip, sizeof(ip));
        cursor = next_wifi_next_token(cursor, gateway, sizeof(gateway));
        next_wifi_next_token(cursor, netmask, sizeof(netmask));
        if (ip[0] != '\0' && gateway[0] != '\0' && netmask[0] != '\0')
        {
            snprintf(wifi->ap_ip, sizeof(wifi->ap_ip), "%s", ip);
            snprintf(wifi->ap_gateway, sizeof(wifi->ap_gateway), "%s",
                     gateway);
            snprintf(wifi->ap_netmask, sizeof(wifi->ap_netmask), "%s",
                     netmask);
            next_wifi_queue_text(wifi, "OK\r\n");
        }
        else
        {
            next_wifi_queue_text(wifi, "ERROR\r\n");
        }
        return true;
    }
    if (strcmp(command, "AT+CIPSTAMAC?") == 0 ||
        strcmp(command, "AT+CIPSTAMAC_CUR?") == 0 ||
        strcmp(command, "AT+CIPSTAMAC_DEF?") == 0)
    {
        char response[64];
        snprintf(response, sizeof(response), "+CIPSTAMAC:\"%s\"\r\nOK\r\n",
                 wifi->station_mac);
        next_wifi_queue_text(wifi, response);
        return true;
    }
    if (strcmp(command, "AT+CIPAPMAC?") == 0 ||
        strcmp(command, "AT+CIPAPMAC_CUR?") == 0 ||
        strcmp(command, "AT+CIPAPMAC_DEF?") == 0)
    {
        char response[64];
        snprintf(response, sizeof(response), "+CIPAPMAC:\"%s\"\r\nOK\r\n",
                 wifi->ap_mac);
        next_wifi_queue_text(wifi, response);
        return true;
    }
    if (next_wifi_starts_with(command, "AT+CIPSTAMAC") ||
        next_wifi_starts_with(command, "AT+CIPAPMAC"))
    {
        const bool station = next_wifi_starts_with(command, "AT+CIPSTAMAC");
        char mac[18];
        const char *value = strchr(command, '=');
        if (value != NULL)
        {
            next_wifi_next_token(value + 1, mac, sizeof(mac));
            if (mac[0] != '\0')
            {
                snprintf(station ? wifi->station_mac : wifi->ap_mac,
                         sizeof(wifi->station_mac), "%s", mac);
            }
        }
        next_wifi_queue_text(wifi, "OK\r\n");
        return true;
    }
    if (strcmp(command, "AT+CIPDNS?") == 0 ||
        strcmp(command, "AT+CIPDNS_CUR?") == 0 ||
        strcmp(command, "AT+CIPDNS_DEF?") == 0)
    {
        char response[160];
        size_t position = 0;
        int written = snprintf(response, sizeof(response), "+CIPDNS:%u",
                               wifi->dns_count != 0 ? 1u : 0u);
        if (written < 0 || (size_t)written >= sizeof(response))
        {
            next_wifi_queue_text(wifi, "ERROR\r\n");
            return true;
        }
        position = (size_t)written;
        for (unsigned i = 0; i < wifi->dns_count && i < 3; ++i)
        {
            written = snprintf(response + position, sizeof(response) - position,
                               ",\"%s\"", wifi->dns_server[i]);
            if (written < 0 || (size_t)written >= sizeof(response) - position)
            {
                next_wifi_queue_text(wifi, "ERROR\r\n");
                return true;
            }
            position += (size_t)written;
        }
        written = snprintf(response + position, sizeof(response) - position,
                           "\r\nOK\r\n");
        if (written < 0 || (size_t)written >= sizeof(response) - position)
        {
            next_wifi_queue_text(wifi, "ERROR\r\n");
            return true;
        }
        next_wifi_queue_text(wifi, response);
        return true;
    }
    if (strcmp(command, "AT+CIPDNS=?") == 0 ||
        strcmp(command, "AT+CIPDNS_CUR=?") == 0 ||
        strcmp(command, "AT+CIPDNS_DEF=?") == 0)
    {
        next_wifi_queue_text(wifi, "+CIPDNS:(enable,server)\r\nOK\r\n");
        return true;
    }
    if (next_wifi_starts_with(command, "AT+CIPDNS=") ||
        next_wifi_starts_with(command, "AT+CIPDNS_CUR=") ||
        next_wifi_starts_with(command, "AT+CIPDNS_DEF="))
    {
        const char *cursor = strchr(command, '=') + 1;
        char enable[8];
        unsigned enabled = 0;
        unsigned count = 0;
        cursor = next_wifi_next_token(cursor, enable, sizeof(enable));
        if (next_wifi_parse_uint(enable, &enabled))
        {
            while (count < 3)
            {
                char server[16];
                cursor = next_wifi_next_token(cursor, server, sizeof(server));
                if (server[0] == '\0')
                    break;
                snprintf(wifi->dns_server[count],
                         sizeof(wifi->dns_server[count]), "%s", server);
                ++count;
            }
            wifi->dns_count = enabled ? count : 0;
            if (enabled && wifi->dns_count == 0)
            {
                snprintf(wifi->dns_server[0],
                         sizeof(wifi->dns_server[0]), "%s", "8.8.8.8");
                wifi->dns_count = 1;
            }
            next_wifi_queue_text(wifi, "OK\r\n");
        }
        else
        {
            next_wifi_queue_text(wifi, "ERROR\r\n");
        }
        return true;
    }
    if (strcmp(command, "AT+CWCOUNTRY?") == 0 ||
        strcmp(command, "AT+CWCOUNTRY_CUR?") == 0 ||
        strcmp(command, "AT+CWCOUNTRY_DEF?") == 0)
    {
        next_wifi_queue_text(wifi,
                             "+CWCOUNTRY:0,\"CN\",1,13\r\nOK\r\n");
        return true;
    }
    if (strcmp(command, "AT+CWCOUNTRY=?") == 0 ||
        strcmp(command, "AT+CWCOUNTRY_CUR=?") == 0 ||
        strcmp(command, "AT+CWCOUNTRY_DEF=?") == 0)
    {
        next_wifi_queue_text(wifi,
                             "+CWCOUNTRY:(0-4),(CN,JP,US),(1-14),(1-14)\r\n"
                             "OK\r\n");
        return true;
    }
    if (next_wifi_starts_with(command, "AT+CWCOUNTRY"))
    {
        next_wifi_queue_text(wifi, "OK\r\n");
        return true;
    }
    if (strcmp(command, "AT+CWSAP?") == 0 ||
        strcmp(command, "AT+CWSAP_CUR?") == 0 ||
        strcmp(command, "AT+CWSAP_DEF?") == 0)
    {
        char response[224];
        snprintf(response, sizeof(response),
                 "+CWSAP:\"%s\",\"%s\",%u,%u,%u,%u\r\nOK\r\n",
                 wifi->ap_ssid, wifi->ap_password, wifi->ap_channel,
                 wifi->ap_encryption, wifi->ap_max_connections,
                 wifi->ap_hidden);
        next_wifi_queue_text(wifi, response);
        return true;
    }
    if (strcmp(command, "AT+CWSAP=?") == 0 ||
        strcmp(command, "AT+CWSAP_CUR=?") == 0 ||
        strcmp(command, "AT+CWSAP_DEF=?") == 0)
    {
        next_wifi_queue_text(
            wifi,
            "+CWSAP:(SSID,password,channel,ecn,max connection,ssid hidden)\r\n"
            "OK\r\n");
        return true;
    }
    if (next_wifi_starts_with(command, "AT+CWSAP=") ||
        next_wifi_starts_with(command, "AT+CWSAP_CUR=") ||
        next_wifi_starts_with(command, "AT+CWSAP_DEF="))
    {
        const char *cursor = strchr(command, '=') + 1;
        char ssid[33];
        char password[65];
        char channel[8];
        char encryption[8];
        char maximum[8];
        char hidden[8];
        unsigned parsed;
        cursor = next_wifi_next_token(cursor, ssid, sizeof(ssid));
        cursor = next_wifi_next_token(cursor, password, sizeof(password));
        cursor = next_wifi_next_token(cursor, channel, sizeof(channel));
        cursor = next_wifi_next_token(cursor, encryption, sizeof(encryption));
        cursor = next_wifi_next_token(cursor, maximum, sizeof(maximum));
        next_wifi_next_token(cursor, hidden, sizeof(hidden));
        if (ssid[0] != '\0' && next_wifi_parse_uint(channel, &parsed) &&
            parsed >= 1 && parsed <= 13)
        {
            snprintf(wifi->ap_ssid, sizeof(wifi->ap_ssid), "%s", ssid);
            snprintf(wifi->ap_password, sizeof(wifi->ap_password), "%s",
                     password);
            wifi->ap_channel = parsed;
            if (next_wifi_parse_uint(encryption, &parsed) && parsed <= 4)
                wifi->ap_encryption = parsed;
            if (next_wifi_parse_uint(maximum, &parsed) && parsed >= 1)
                wifi->ap_max_connections = parsed;
            if (next_wifi_parse_uint(hidden, &parsed) && parsed <= 1)
                wifi->ap_hidden = parsed;
            wifi->wps_enabled = false;
            next_wifi_queue_text(wifi, "OK\r\n");
        }
        else
        {
            next_wifi_queue_text(wifi, "ERROR\r\n");
        }
        return true;
    }
    if (strcmp(command, "AT+CWDHCP?") == 0)
    {
        char response[40];
        snprintf(response, sizeof(response), "+CWDHCP:%u,%u\r\nOK\r\n",
                 wifi->dhcp_station, wifi->dhcp_ap);
        next_wifi_queue_text(wifi, response);
        return true;
    }
    if (strcmp(command, "AT+CWDHCP_CUR?") == 0 ||
        strcmp(command, "AT+CWDHCP_DEF?") == 0)
    {
        char response[40];
        snprintf(response, sizeof(response), "+CWDHCP:%u\r\nOK\r\n",
                 wifi->dhcp_station);
        next_wifi_queue_text(wifi, response);
        return true;
    }
    if (strcmp(command, "AT+CWDHCP=?") == 0 ||
        strcmp(command, "AT+CWDHCP_CUR=?") == 0 ||
        strcmp(command, "AT+CWDHCP_DEF=?") == 0)
    {
        next_wifi_queue_text(wifi, "+CWDHCP:(0-2),(0-1)\r\nOK\r\n");
        return true;
    }
    if (next_wifi_starts_with(command, "AT+CWDHCP=") ||
        next_wifi_starts_with(command, "AT+CWDHCP_CUR=") ||
        next_wifi_starts_with(command, "AT+CWDHCP_DEF="))
    {
        const char *cursor = strchr(command, '=') + 1;
        const bool extended = next_wifi_starts_with(command, "AT+CWDHCP=");
        char first[8];
        char second[8];
        unsigned mode = 2;
        unsigned enabled = 0;
        cursor = next_wifi_next_token(cursor, first, sizeof(first));
        next_wifi_next_token(cursor, second, sizeof(second));
        if (extended)
        {
            if (!next_wifi_parse_uint(first, &mode) || mode > 2 ||
                !next_wifi_parse_uint(second, &enabled) || enabled > 1)
            {
                next_wifi_queue_text(wifi, "ERROR\r\n");
                return true;
            }
        }
        else if (!next_wifi_parse_uint(first, &enabled) || enabled > 1)
        {
            next_wifi_queue_text(wifi, "ERROR\r\n");
            return true;
        }
        if ((mode & 1) != 0)
            wifi->dhcp_station = enabled;
        if ((mode & 2) != 0)
            wifi->dhcp_ap = enabled;
        next_wifi_queue_text(wifi, "OK\r\n");
        return true;
    }
    if (next_wifi_starts_with(command, "AT+CWJEAP="))
    {
        next_wifi_queue_text(wifi, "OK\r\n");
        return true;
    }
    if (strcmp(command, "AT+CWSTARTDISCOVER") == 0 ||
        strcmp(command, "AT+CWSTOPDISCOVER") == 0)
    {
        next_wifi_queue_text(wifi, "OK\r\n");
        return true;
    }
    if (strcmp(command, "AT+MDNS?") == 0)
    {
        char response[192];
        snprintf(response, sizeof(response),
                 "+MDNS:%u,\"%s\",\"%s\",%u\r\nOK\r\n",
                 wifi->mdns_enabled ? 1u : 0u, wifi->mdns_host,
                 wifi->mdns_server, wifi->mdns_port);
        next_wifi_queue_text(wifi, response);
        return true;
    }
    if (next_wifi_starts_with(command, "AT+MDNS="))
    {
        const char *cursor = strchr(command, '=') + 1;
        char enabled[8];
        char host[64];
        char server[64];
        char port[8];
        unsigned parsed;
        cursor = next_wifi_next_token(cursor, enabled, sizeof(enabled));
        cursor = next_wifi_next_token(cursor, host, sizeof(host));
        cursor = next_wifi_next_token(cursor, server, sizeof(server));
        next_wifi_next_token(cursor, port, sizeof(port));
        if (!next_wifi_parse_uint(enabled, &parsed) || parsed > 1)
        {
            next_wifi_queue_text(wifi, "ERROR\r\n");
            return true;
        }
        wifi->mdns_enabled = parsed != 0;
        if (!wifi->mdns_enabled)
        {
            next_wifi_queue_text(wifi, "OK\r\n");
            return true;
        }
        if (host[0] != '\0')
            snprintf(wifi->mdns_host, sizeof(wifi->mdns_host), "%s", host);
        if (server[0] != '\0')
            snprintf(wifi->mdns_server, sizeof(wifi->mdns_server), "%s",
                     server);
        if (next_wifi_parse_uint(port, &parsed) && parsed != 0)
            wifi->mdns_port = parsed;
        next_wifi_queue_text(wifi, "OK\r\n");
        return true;
    }
    if (strcmp(command, "AT+CIPSNTPCFG?") == 0)
    {
        char response[128];
        char timezone[16];
        next_wifi_format_timezone(wifi->sntp_timezone, timezone,
                                  sizeof(timezone));
        snprintf(response, sizeof(response),
                 "+CIPSNTPCFG:%u,%s,\"%s\"\r\nOK\r\n", wifi->sntp_enabled,
                 timezone, wifi->sntp_server[0]);
        next_wifi_queue_text(wifi, response);
        return true;
    }
    if (next_wifi_starts_with(command, "AT+CIPSNTPCFG="))
    {
        const char *cursor = strchr(command, '=') + 1;
        char enabled[8];
        char timezone[16];
        unsigned parsed;
        int minutes;
        cursor = next_wifi_next_token(cursor, enabled, sizeof(enabled));
        cursor = next_wifi_next_token(cursor, timezone, sizeof(timezone));
        if (!next_wifi_parse_uint(enabled, &parsed) || parsed > 1 ||
            !next_wifi_parse_timezone(timezone, &minutes))
        {
            next_wifi_queue_text(wifi, "ERROR\r\n");
            return true;
        }
        wifi->sntp_enabled = parsed;
        wifi->sntp_timezone = minutes;
        for (unsigned i = 0; i < 3; ++i)
        {
            char server[64];
            cursor = next_wifi_next_token(cursor, server, sizeof(server));
            if (server[0] == '\0')
                break;
            snprintf(wifi->sntp_server[i], sizeof(wifi->sntp_server[i]),
                     "%s", server);
        }
        next_wifi_queue_text(wifi, "OK\r\n");
        return true;
    }
    if (strcmp(command, "AT+CIPSNTPTIME?") == 0)
    {
        char timestamp[64];
        char response[96];
        if (!wifi->sntp_enabled)
        {
            next_wifi_queue_text(wifi, "ERROR\r\n");
            return true;
        }
        next_wifi_format_sntp_time(wifi, timestamp, sizeof(timestamp));
        snprintf(response, sizeof(response), "+CIPSNTPTIME:%s\r\nOK\r\n",
                 timestamp);
        next_wifi_queue_text(wifi, response);
        return true;
    }
    if (strcmp(command, "AT+CIPSNTPTIME") == 0)
    {
        char timestamp[64];
        char response[96];
        next_wifi_format_sntp_time(wifi, timestamp, sizeof(timestamp));
        snprintf(response, sizeof(response), "+CIPSNTPTIME:%s\r\nOK\r\n",
                 timestamp);
        next_wifi_queue_text(wifi, response);
        return true;
    }
    if (strcmp(command, "AT+CWLAPOPT?") == 0)
    {
        next_wifi_queue_text(wifi, "+CWLAPOPT:127,0\r\nOK\r\n");
        return true;
    }
    if (strcmp(command, "AT+CWSTARTSMART") == 0 ||
        strcmp(command, "AT+CWSTOPSMART") == 0)
    {
        wifi->wps_enabled = strcmp(command, "AT+CWSTARTSMART") == 0;
        next_wifi_queue_text(wifi, "OK\r\n");
        return true;
    }
    if (strcmp(command, "AT+WPS?") == 0)
    {
        char response[32];
        snprintf(response, sizeof(response), "+WPS:%u\r\nOK\r\n",
                 wifi->wps_enabled ? 1u : 0u);
        next_wifi_queue_text(wifi, response);
        return true;
    }
    if (next_wifi_starts_with(command, "AT+WPS=") ||
        strcmp(command, "AT+WPSSTART") == 0 ||
        strcmp(command, "AT+WPSSTOP") == 0)
    {
        if (strcmp(command, "AT+WPSSTART") == 0)
            wifi->wps_enabled = true;
        else if (strcmp(command, "AT+WPSSTOP") == 0)
            wifi->wps_enabled = false;
        else
        {
            const char *value = strchr(command, '=');
            unsigned parsed = 0;
            if (value != NULL)
                next_wifi_parse_uint(value + 1, &parsed);
            wifi->wps_enabled = parsed != 0;
        }
        next_wifi_queue_text(wifi, "OK\r\n");
        return true;
    }
    return false;
}

static bool next_wifi_handle_connection_command(NextWifi *wifi,
                                                const char *command)
{
    if (strcmp(command, "AT+CIPMUX?") == 0)
    {
        next_wifi_queue_text(wifi, wifi->multiplex
            ? "+CIPMUX:1\r\nOK\r\n" : "+CIPMUX:0\r\nOK\r\n");
        return true;
    }
    if (strcmp(command, "AT+CIPMUX=0") == 0 ||
        strcmp(command, "AT+CIPMUX=1") == 0)
    {
        const bool enabled = command[strlen(command) - 1] == '1';
        bool busy = wifi->listener != INVALID_SOCKET;
        for (unsigned i = 0; i < NEXT_WIFI_MAX_CONNECTIONS; ++i)
            busy = busy || wifi->connections[i].active;
        if (enabled != wifi->multiplex && busy)
        {
            next_wifi_queue_text(wifi, "ERROR\r\n");
            return true;
        }
        wifi->multiplex = enabled;
        if (!enabled)
        {
            wifi->cipmode = false;
            wifi->transparent = false;
        }
        next_wifi_queue_text(wifi, "OK\r\n");
        return true;
    }
    if (strcmp(command, "AT+CIPMODE?") == 0)
    {
        next_wifi_queue_text(wifi, wifi->cipmode
            ? "+CIPMODE:1\r\nOK\r\n" : "+CIPMODE:0\r\nOK\r\n");
        return true;
    }
    if (strcmp(command, "AT+CIPMODE=0") == 0 ||
        strcmp(command, "AT+CIPMODE=1") == 0)
    {
        const bool enabled = command[strlen(command) - 1] == '1';
        if (enabled && (wifi->multiplex ||
                        wifi->listener != INVALID_SOCKET))
        {
            next_wifi_queue_text(wifi, "ERROR\r\n");
            return true;
        }
        wifi->cipmode = enabled;
        if (!enabled)
        {
            wifi->transparent = false;
            wifi->transparent_pluses = 0;
        }
        next_wifi_queue_text(wifi, "OK\r\n");
        return true;
    }
    if (strcmp(command, "AT+CIPDINFO?") == 0)
    {
        next_wifi_queue_text(wifi, wifi->cipdinfo
            ? "+CIPDINFO:1\r\nOK\r\n" : "+CIPDINFO:0\r\nOK\r\n");
        return true;
    }
    if (strcmp(command, "AT+CIPDINFO=0") == 0 ||
        strcmp(command, "AT+CIPDINFO=1") == 0)
    {
        wifi->cipdinfo = command[strlen(command) - 1] == '1';
        next_wifi_queue_text(wifi, "OK\r\n");
        return true;
    }
    if (strcmp(command, "AT+CIPRECVCFG?") == 0)
    {
        next_wifi_queue_text(wifi, wifi->recv_mode
            ? "+CIPRECVCFG:1\r\nOK\r\n" : "+CIPRECVCFG:0\r\nOK\r\n");
        return true;
    }
    if (strcmp(command, "AT+CIPRECVCFG=0") == 0 ||
        strcmp(command, "AT+CIPRECVCFG=1") == 0)
    {
        const bool enabled = command[strlen(command) - 1] == '1';
        wifi->recv_mode = enabled;
        if (!enabled)
        {
            for (int i = 0; i < NEXT_WIFI_MAX_CONNECTIONS; ++i)
                next_wifi_deliver_passive(wifi, i);
        }
        next_wifi_queue_text(wifi, "OK\r\n");
        return true;
    }
    if (strcmp(command, "AT+CIPRECVMODE?") == 0)
    {
        next_wifi_queue_text(wifi, wifi->recv_mode
            ? "+CIPRECVMODE:1\r\nOK\r\n" : "+CIPRECVMODE:0\r\nOK\r\n");
        return true;
    }
    if (strcmp(command, "AT+CIPRECVLEN?") == 0)
    {
        char response[128];
        size_t position = 0;
        bool first = true;
        int written = snprintf(response, sizeof(response), "+CIPRECVLEN:");
        if (written < 0 || (size_t)written >= sizeof(response))
        {
            next_wifi_queue_text(wifi, "ERROR\r\n");
            return true;
        }
        position = (size_t)written;
        for (unsigned i = 0; i < NEXT_WIFI_MAX_CONNECTIONS; ++i)
        {
            if (!wifi->connections[i].active)
                continue;
            written = snprintf(
                response + position, sizeof(response) - position, "%s%u",
                first ? "" : ",", (unsigned)wifi->connections[i].passive_length);
            if (written < 0 || (size_t)written >= sizeof(response) - position)
            {
                next_wifi_queue_text(wifi, "ERROR\r\n");
                return true;
            }
            position += (size_t)written;
            first = false;
        }
        written = snprintf(response + position, sizeof(response) - position,
                           "\r\nOK\r\n");
        if (written < 0 || (size_t)written >= sizeof(response) - position)
        {
            next_wifi_queue_text(wifi, "ERROR\r\n");
            return true;
        }
        next_wifi_queue_text(wifi, response);
        return true;
    }
    if (next_wifi_starts_with(command, "AT+CIPRECVDATA="))
    {
        int id = 0;
        unsigned length = 0;
        int fields;
        const char *arguments = command + strlen("AT+CIPRECVDATA=");
        if (wifi->multiplex)
        {
            fields = sscanf(arguments, "%d,%u", &id, &length);
            if (fields != 2)
                length = 0;
        }
        else if (sscanf(arguments, "%u", &length) != 1)
        {
            length = 0;
        }
        if (id < 0 || id >= NEXT_WIFI_MAX_CONNECTIONS || length == 0 ||
            !wifi->connections[id].active ||
            wifi->connections[id].passive_length == 0)
        {
            next_wifi_queue_text(wifi, "ERROR\r\n");
            return true;
        }
        if (length > wifi->connections[id].passive_length)
            length = (unsigned)wifi->connections[id].passive_length;
        {
            char header[48];
            NextWifiConnection *connection = &wifi->connections[id];
            if (wifi->multiplex)
                snprintf(header, sizeof(header), "+CIPRECVDATA:%d,%u,",
                         id, length);
            else
                snprintf(header, sizeof(header), "+CIPRECVDATA:%u,", length);
            next_wifi_queue_text(wifi, header);
            next_wifi_queue_bytes(wifi, connection->passive, length);
            memmove(connection->passive, connection->passive + length,
                    connection->passive_length - length);
            connection->passive_length -= length;
            next_wifi_queue_text(wifi, "\r\nOK\r\n");
        }
        return true;
    }
    if (strcmp(command, "AT+CIPSERVER?") == 0)
    {
        char response[48];
        if (wifi->server_enabled)
        {
            snprintf(response, sizeof(response), "+CIPSERVER:1,%u\r\nOK\r\n",
                     wifi->server_port);
        }
        else
        {
            snprintf(response, sizeof(response), "+CIPSERVER:0\r\nOK\r\n");
        }
        next_wifi_queue_text(wifi, response);
        return true;
    }
    if (strcmp(command, "AT+CIPSERVER=0") == 0)
    {
        for (unsigned i = 0; i < NEXT_WIFI_MAX_CONNECTIONS; ++i)
        {
            if (wifi->connections[i].active && wifi->connections[i].server)
            {
                next_wifi_close_connection(&wifi->connections[i]);
                next_wifi_connection_notice(wifi, (int)i, "CLOSED");
            }
        }
        next_wifi_close_listener(wifi);
        next_wifi_queue_text(wifi, "OK\r\n");
        return true;
    }
    if (next_wifi_starts_with(command, "AT+CIPSERVER="))
    {
        int mode = 0;
        unsigned port = 0;
        const char *arguments = command + strlen("AT+CIPSERVER=");
        int fields = sscanf(arguments, "%d,%u", &mode, &port);
        if (!wifi->multiplex)
        {
            next_wifi_queue_text(wifi, "ERROR\r\n");
            return true;
        }
        if (mode != 1 || fields != 2 || !next_wifi_open_listener(wifi, port))
        {
            next_wifi_queue_text(wifi, "ERROR\r\n");
            return true;
        }
        next_wifi_queue_text(wifi, "OK\r\n");
        return true;
    }
    if (strcmp(command, "AT+CIPSERVERMAXCONN?") == 0)
    {
        char response[48];
        snprintf(response, sizeof(response), "+CIPSERVERMAXCONN:%u\r\nOK\r\n",
                 wifi->server_max_connections);
        next_wifi_queue_text(wifi, response);
        return true;
    }
    if (next_wifi_starts_with(command, "AT+CIPSERVERMAXCONN="))
    {
        unsigned maximum;
        if (next_wifi_parse_uint(command + strlen("AT+CIPSERVERMAXCONN="),
                                 &maximum) &&
            maximum >= 1 && maximum <= NEXT_WIFI_MAX_CONNECTIONS)
        {
            wifi->server_max_connections = maximum;
            next_wifi_queue_text(wifi, "OK\r\n");
        }
        else
        {
            next_wifi_queue_text(wifi, "ERROR\r\n");
        }
        return true;
    }
    if (strcmp(command, "AT+CIPSTO?") == 0)
    {
        char response[48];
        snprintf(response, sizeof(response), "+CIPSTO:%u\r\nOK\r\n",
                 (unsigned)wifi->server_timeout);
        next_wifi_queue_text(wifi, response);
        return true;
    }
    if (next_wifi_starts_with(command, "AT+CIPSTO="))
    {
        unsigned timeout;
        if (next_wifi_parse_uint(command + strlen("AT+CIPSTO="), &timeout) &&
            timeout <= 7200)
        {
            wifi->server_timeout = timeout;
            next_wifi_queue_text(wifi, "OK\r\n");
        }
        else
        {
            next_wifi_queue_text(wifi, "ERROR\r\n");
        }
        return true;
    }
    if (next_wifi_starts_with(command, "AT+CIPSTART="))
    {
        int id;
        unsigned port;
        char type[8];
        char host[256];
        bool has_slot = true;
        if (!next_wifi_parse_cipstart(command + strlen("AT+CIPSTART="),
                                      wifi->multiplex, &id, type, sizeof(type),
                                      host, sizeof(host), &port))
        {
            next_wifi_queue_text(wifi, "ERROR\r\n");
            return true;
        }
        if (id < 0 || id >= NEXT_WIFI_MAX_CONNECTIONS)
        {
            next_wifi_queue_text(wifi, "ERROR\r\n");
            return true;
        }
        for (unsigned i = 0; i < NEXT_WIFI_MAX_CONNECTIONS; ++i)
            has_slot = has_slot && !wifi->connections[i].active;
        if (wifi->connections[id].active ||
            (!wifi->multiplex && !has_slot))
        {
            next_wifi_queue_text(wifi,
                                 "ALREADY CONNECTED\r\nERROR\r\n");
            return true;
        }
        if (next_wifi_open_connection(wifi, id, type, host, port))
        {
            next_wifi_connection_notice(wifi, id, "CONNECT");
            next_wifi_queue_text(wifi, "OK\r\n");
        }
        else
        {
            next_wifi_queue_text(wifi, "ERROR\r\n");
        }
        return true;
    }
    if (strcmp(command, "AT+CIPSEND") == 0)
    {
        if (wifi->cipmode && !wifi->multiplex &&
            wifi->connections[0].active)
        {
            next_wifi_begin_transparent(wifi);
        }
        else
        {
            next_wifi_queue_text(wifi, "ERROR\r\n");
        }
        return true;
    }
    if (next_wifi_starts_with(command, "AT+CIPSEND="))
    {
        next_wifi_begin_send(wifi, command + strlen("AT+CIPSEND="));
        return true;
    }
    if (next_wifi_starts_with(command, "AT+CIPSENDEX="))
    {
        next_wifi_begin_send(wifi, command + strlen("AT+CIPSENDEX="));
        return true;
    }
    if (next_wifi_starts_with(command, "AT+CIPSENDBUF="))
    {
        next_wifi_begin_send(wifi, command + strlen("AT+CIPSENDBUF="));
        return true;
    }
    if (strcmp(command, "AT+CIPCLOSE") == 0 ||
        next_wifi_starts_with(command, "AT+CIPCLOSE="))
    {
        int id = 0;
        if (wifi->multiplex &&
            (!next_wifi_starts_with(command, "AT+CIPCLOSE=") ||
             sscanf(command + strlen("AT+CIPCLOSE="), "%d", &id) != 1))
        {
            next_wifi_queue_text(wifi, "ERROR\r\n");
        }
        else if (id >= 0 && id < NEXT_WIFI_MAX_CONNECTIONS &&
                 wifi->connections[id].active)
        {
            wifi->transparent = false;
            wifi->transparent_pluses = 0;
            next_wifi_close_connection(&wifi->connections[id]);
            next_wifi_connection_notice(wifi, id, "CLOSED");
            next_wifi_queue_text(wifi, "OK\r\n");
        }
        else
        {
            next_wifi_queue_text(wifi, "ERROR\r\n");
        }
        return true;
    }
    if (strcmp(command, "AT+CIPSTATUS") == 0)
    {
        next_wifi_report_status(wifi);
        return true;
    }
    if (next_wifi_starts_with(command, "AT+CIPDOMAIN="))
    {
        char host[256];
        char address[64];
        const char *arguments = command + strlen("AT+CIPDOMAIN=");
        char response[96];
        next_wifi_copy_unquoted(host, sizeof(host),
                                next_wifi_trim_quotes(arguments));
        if (wifi->station_connected && host[0] != '\0' &&
            next_wifi_resolve_host(wifi, host, address, sizeof(address)))
        {
            snprintf(response, sizeof(response), "+CIPDOMAIN:%s\r\nOK\r\n",
                     address);
            next_wifi_queue_text(wifi, response);
        }
        else
        {
            next_wifi_queue_text(wifi, "ERROR\r\n");
        }
        return true;
    }
    if (strcmp(command, "AT+CIPBUFSTATUS?") == 0)
    {
        next_wifi_queue_text(wifi, "+CIPBUFSTATUS:0,0,0\r\nOK\r\n");
        return true;
    }
    if (strcmp(command, "AT+CIPBUFRESET") == 0)
    {
        next_wifi_queue_text(wifi, "OK\r\n");
        return true;
    }
    if (next_wifi_starts_with(command, "AT+CIPSTARTEX="))
    {
        int id;
        unsigned port;
        char type[8];
        char host[256];
        if (!next_wifi_parse_cipstart(command + strlen("AT+CIPSTARTEX="),
                                      false, &id, type, sizeof(type),
                                      host, sizeof(host), &port))
        {
            next_wifi_queue_text(wifi, "ERROR\r\n");
            return true;
        }
        if (wifi->multiplex)
        {
            while (id < NEXT_WIFI_MAX_CONNECTIONS && wifi->connections[id].active)
                ++id;
        }
        if (id >= NEXT_WIFI_MAX_CONNECTIONS || wifi->connections[id].active ||
            !next_wifi_open_connection(wifi, id, type, host, port))
        {
            next_wifi_queue_text(wifi, "ERROR\r\n");
            return true;
        }
        next_wifi_connection_notice(wifi, id, "CONNECT");
        next_wifi_queue_text(wifi, "OK\r\n");
        return true;
    }
    if (strcmp(command, "AT+CIPSTATE?") == 0)
    {
        char response[192];
        for (unsigned i = 0; i < NEXT_WIFI_MAX_CONNECTIONS; ++i)
        {
            const NextWifiConnection *connection = &wifi->connections[i];
            if (!connection->active)
                continue;
            snprintf(response, sizeof(response),
                     "+CIPSTATE:%u,\"%s\",\"%s\",%u,%u,0\r\n", i,
                     connection->type,
                     connection->peer_host[0] != '\0' ? connection->peer_host
                                                     : connection->host,
                     connection->remote_port, connection->local_port);
            next_wifi_queue_text(wifi, response);
        }
        next_wifi_queue_text(wifi, "OK\r\n");
        return true;
    }
    if (strcmp(command, "AT+CIPSTATE=?") == 0)
    {
        next_wifi_queue_text(wifi, "+CIPSTATE:(link ID)\r\nOK\r\n");
        return true;
    }
    if (strcmp(command, "AT+CIPCLOSEMODE?") == 0)
    {
        char response[40];
        snprintf(response, sizeof(response), "+CIPCLOSEMODE:%u\r\nOK\r\n",
                 wifi->close_mode);
        next_wifi_queue_text(wifi, response);
        return true;
    }
    if (next_wifi_starts_with(command, "AT+CIPCLOSEMODE="))
    {
        unsigned mode;
        if (next_wifi_parse_uint(command + strlen("AT+CIPCLOSEMODE="),
                                 &mode) &&
            mode <= 1)
        {
            wifi->close_mode = mode;
            next_wifi_queue_text(wifi, "OK\r\n");
        }
        else
        {
            next_wifi_queue_text(wifi, "ERROR\r\n");
        }
        return true;
    }
    if (strcmp(command, "AT+CIPCHECKSEQ?") == 0)
    {
        char response[40];
        snprintf(response, sizeof(response), "+CIPCHECKSEQ:%u\r\nOK\r\n",
                 wifi->check_seq);
        next_wifi_queue_text(wifi, response);
        return true;
    }
    if (next_wifi_starts_with(command, "AT+CIPCHECKSEQ="))
    {
        unsigned enabled;
        if (next_wifi_parse_uint(command + strlen("AT+CIPCHECKSEQ="),
                                 &enabled) &&
            enabled <= 1)
        {
            wifi->check_seq = enabled;
            next_wifi_queue_text(wifi, "OK\r\n");
        }
        else
        {
            next_wifi_queue_text(wifi, "ERROR\r\n");
        }
        return true;
    }
    if (strcmp(command, "AT+CIPRECONNINTV?") == 0)
    {
        char response[40];
        snprintf(response, sizeof(response), "+CIPRECONNINTV:%u\r\nOK\r\n",
                 wifi->reconnection_interval);
        next_wifi_queue_text(wifi, response);
        return true;
    }
    if (next_wifi_starts_with(command, "AT+CIPRECONNINTV="))
    {
        unsigned interval;
        if (next_wifi_parse_uint(command + strlen("AT+CIPRECONNINTV="),
                                 &interval) &&
            interval >= 1 && interval <= 3600)
        {
            wifi->reconnection_interval = interval;
            next_wifi_queue_text(wifi, "OK\r\n");
        }
        else
        {
            next_wifi_queue_text(wifi, "ERROR\r\n");
        }
        return true;
    }
    if (strcmp(command, "AT+CIPTCPOPT?") == 0)
    {
        next_wifi_queue_text(wifi, "+CIPTCPOPT:0,0,0,0\r\nOK\r\n");
        return true;
    }
    if (next_wifi_starts_with(command, "AT+CIPTCPOPT="))
    {
        next_wifi_queue_text(wifi, "OK\r\n");
        return true;
    }
    if (strcmp(command, "AT+CIPIOSET?") == 0)
    {
        next_wifi_queue_text(wifi, "+CIPIOSET:0,0\r\nOK\r\n");
        return true;
    }
    if (next_wifi_starts_with(command, "AT+CIPIOSET=") ||
        strcmp(command, "AT+CIPIOGET") == 0)
    {
        next_wifi_queue_text(wifi, "OK\r\n");
        return true;
    }
    if (strcmp(command, "AT+CIPMODE=?") == 0)
    {
        next_wifi_queue_text(wifi, "+CIPMODE:(0-1)\r\nOK\r\n");
        return true;
    }
    if (strcmp(command, "AT+CIPMUX=?") == 0)
    {
        next_wifi_queue_text(wifi, "+CIPMUX:(0-1)\r\nOK\r\n");
        return true;
    }
    if (strcmp(command, "AT+CIPDINFO=?") == 0)
    {
        next_wifi_queue_text(wifi, "+CIPDINFO:(0-1)\r\nOK\r\n");
        return true;
    }
    if (strcmp(command, "AT+CIPRECVCFG=?") == 0 ||
        strcmp(command, "AT+CIPRECVMODE=?") == 0)
    {
        next_wifi_queue_text(wifi, "+CIPRECVMODE:(0-1)\r\nOK\r\n");
        return true;
    }
    if (strcmp(command, "AT+CIPRECVMODE=0") == 0 ||
        strcmp(command, "AT+CIPRECVMODE=1") == 0)
    {
        const bool passive = command[strlen(command) - 1] == '1';
        wifi->recv_mode = passive;
        if (!passive)
        {
            for (int i = 0; i < NEXT_WIFI_MAX_CONNECTIONS; ++i)
                next_wifi_deliver_passive(wifi, i);
        }
        next_wifi_queue_text(wifi, "OK\r\n");
        return true;
    }
    if (next_wifi_starts_with(command, "AT+CIPSSLSNI="))
    {
        const char *args = command + sizeof("AT+CIPSSLSNI=") - 1;
        unsigned id = 0;
        int consumed = 0;
        if (wifi->multiplex && sscanf(args, "%u,%n", &id, &consumed) != 1)
            id = NEXT_WIFI_MAX_CONNECTIONS;
        args += consumed;
        const size_t length = strlen(args);
        if (id >= NEXT_WIFI_MAX_CONNECTIONS || wifi->connections[id].active ||
            length < 2 || length > 257 || args[0] != '"' || args[length - 1] != '"' ||
            memchr(args + 1, '"', length - 2) != NULL)
        {
            next_wifi_queue_text(wifi, "ERROR\r\n");
            return true;
        }
        memcpy(wifi->tls_server_name[id], args + 1, length - 2);
        wifi->tls_server_name[id][length - 2] = '\0';
        next_wifi_queue_text(wifi, "OK\r\n");
        return true;
    }
    if (next_wifi_starts_with(command, "AT+CIPSSL"))
    {
        next_wifi_queue_text(wifi, "ERROR\r\n");
        return true;
    }
    if (next_wifi_starts_with(command, "AT+SAVETRANSLINK="))
    {
        next_wifi_queue_text(wifi, "OK\r\n");
        return true;
    }

    return false;
}

static void next_wifi_command(NextWifi *wifi, char *command)
{
    char *end;

    while (*command == ' ' || *command == '\t')
        ++command;
    end = command + strlen(command);
    while (end > command &&
           (end[-1] == ' ' || end[-1] == '\t' ||
            end[-1] == '\r' || end[-1] == '\n'))
    {
        --end;
    }
    *end = '\0';
    if (*command == '\0')
        return;

    if (next_wifi_handle_system_command(wifi, command) ||
        next_wifi_handle_wifi_command(wifi, command) ||
        next_wifi_handle_connection_command(wifi, command))
    {
        return;
    }
    next_wifi_queue_text(wifi, "ERROR\r\n");
}

static void next_wifi_process_tx_byte(NextWifi *wifi, uint8_t value)
{
    if (wifi->send_payload != NULL)
    {
        wifi->send_payload[wifi->send_received++] = value;
        if (wifi->send_received == wifi->send_length)
            next_wifi_finish_send(wifi);
        return;
    }
    if (wifi->transparent)
    {
        next_wifi_process_transparent(wifi, value);
        return;
    }
    if (wifi->line_pending)
    {
        if (value == '\n' && wifi->echo)
            next_wifi_queue_bytes(wifi, &value, 1);
        wifi->line_pending = false;
        wifi->line[wifi->line_length] = '\0';
        next_wifi_command(wifi, wifi->line);
        wifi->line_length = 0;
        if (value == '\n')
            return;
    }
    if (wifi->echo)
        next_wifi_queue_bytes(wifi, &value, 1);
    if (value == '\r')
    {
        wifi->line_pending = true;
        return;
    }
    if (value == '\n')
    {
        if (wifi->line_length != 0)
        {
            wifi->line[wifi->line_length] = '\0';
            next_wifi_command(wifi, wifi->line);
            wifi->line_length = 0;
        }
        return;
    }
    if (wifi->line_length + 1 < sizeof(wifi->line))
    {
        wifi->line[wifi->line_length++] = (char)value;
    }
    else
    {
        wifi->line_length = 0;
        next_wifi_queue_text(wifi, "ERROR\r\n");
    }
}

static void next_wifi_poll_connection(NextWifi *wifi, int id)
{
    NextWifiConnection *connection = &wifi->connections[id];
    uint8_t data[NEXT_WIFI_SOCKET_CHUNK];
    size_t free_space;
    size_t maximum;
    int received;

    if (!connection->active)
        return;

    if (wifi->server_enabled && connection->server &&
        wifi->server_timeout != 0 &&
        GetTickCount64() - connection->last_activity >
            (uint64_t)wifi->server_timeout * 1000)
    {
        next_wifi_close_connection(connection);
        next_wifi_connection_notice(wifi, id, "CLOSED");
        return;
    }

    if (wifi->transparent && id == 0)
    {
        free_space = next_wifi_rx_free(wifi);
        if (free_space == 0)
            return;
        maximum = free_space > sizeof(data) ? sizeof(data) : free_space;
        received = next_wifi_recv_socket(wifi, connection, data, maximum);
        if (received > 0)
        {
            connection->last_activity = GetTickCount64();
            next_wifi_queue_bytes(wifi, data, (size_t)received);
        }
        else if (received == 0 ||
                 (received == SOCKET_ERROR &&
                  WSAGetLastError() != WSAEWOULDBLOCK))
        {
            next_wifi_close_connection(connection);
            wifi->transparent = false;
            wifi->transparent_pluses = 0;
            next_wifi_queue_text(wifi, "\r\nCLOSED\r\n");
        }
        return;
    }

    if (wifi->recv_mode)
    {
        size_t room;
        if (connection->passive_length >= sizeof(connection->passive))
            return;
        room = sizeof(connection->passive) - connection->passive_length;
        if (room > sizeof(data))
            room = sizeof(data);
        received = next_wifi_recv_socket(wifi, connection, data, room);
        if (received > 0)
        {
            connection->last_activity = GetTickCount64();
            memcpy(connection->passive + connection->passive_length, data,
                   (size_t)received);
            connection->passive_length += (size_t)received;
        }
        else if (received == 0 ||
                 (received == SOCKET_ERROR &&
                  WSAGetLastError() != WSAEWOULDBLOCK))
        {
            next_wifi_close_connection(connection);
            next_wifi_connection_notice(wifi, id, "CLOSED");
        }
        return;
    }

    if (connection->passive_length != 0)
        next_wifi_deliver_passive(wifi, id);

    free_space = next_wifi_rx_free(wifi);
    if (free_space <= NEXT_WIFI_IPD_HEADROOM)
        return;
    maximum = free_space - NEXT_WIFI_IPD_HEADROOM;
    if (maximum > sizeof(data))
        maximum = sizeof(data);
    received = next_wifi_recv_socket(wifi, connection, data, maximum);
    if (received > 0)
    {
        connection->last_activity = GetTickCount64();
        next_wifi_inject_ipd(wifi, id, connection, data, (size_t)received);
    }
    else if (received == 0 ||
             (received == SOCKET_ERROR && WSAGetLastError() != WSAEWOULDBLOCK))
    {
        next_wifi_close_connection(connection);
        next_wifi_connection_notice(wifi, id, "CLOSED");
    }
}

static void next_wifi_poll_listener(NextWifi *wifi)
{
    for (;;)
    {
        struct sockaddr_storage address;
        int address_size = sizeof(address);
        int slot = -1;
        SOCKET accepted;
        unsigned server_count = 0;

        if (!wifi->server_enabled || wifi->listener == INVALID_SOCKET)
            return;
        for (unsigned i = 0; i < NEXT_WIFI_MAX_CONNECTIONS; ++i)
        {
            if (wifi->connections[i].active && wifi->connections[i].server)
                ++server_count;
        }
        for (unsigned i = 0; i < NEXT_WIFI_MAX_CONNECTIONS; ++i)
        {
            if (!wifi->connections[i].active)
            {
                slot = (int)i;
                break;
            }
        }
        if (slot < 0 || server_count >= wifi->server_max_connections)
            return;

        accepted = accept(wifi->listener, (struct sockaddr *)&address,
                          &address_size);
        if (accepted == INVALID_SOCKET)
            return;
        {
            u_long nonblocking = 1;
            ioctlsocket(accepted, FIONBIO, &nonblocking);
        }
        next_wifi_close_connection(&wifi->connections[slot]);
        wifi->connections[slot].socket = accepted;
        wifi->connections[slot].active = true;
        wifi->connections[slot].server = true;
        snprintf(wifi->connections[slot].type,
                 sizeof(wifi->connections[slot].type), "%s", "TCP");
        snprintf(wifi->connections[slot].host,
                 sizeof(wifi->connections[slot].host), "%s", "0.0.0.0");
        wifi->connections[slot].last_activity = GetTickCount64();
        next_wifi_update_peer(&wifi->connections[slot]);
        next_wifi_connection_notice(wifi, slot, "CONNECT");
    }
}

static DWORD WINAPI next_wifi_thread(void *parameter)
{
    NextWifi *wifi = (NextWifi *)parameter;
    next_wifi_worker_reset(wifi);
    for (;;)
    {
        uint8_t bytes[256];
        size_t count = 0;
        bool enabled;
        bool reset;

        EnterCriticalSection(&wifi->lock);
        enabled = wifi->enabled && !wifi->esp_held && !wifi->esp_bootloader;
        const bool ready = wifi->announce_ready && enabled;
        wifi->announce_ready = false;
        wifi->worker_generation = wifi->generation;
        reset = wifi->reset_requested;
        wifi->reset_requested = false;
        if (wifi->uart_clocked)
        {
            while (count < sizeof(bytes) && wifi->to_esp.count != 0)
                bytes[count++] = next_wifi_wire_pop(&wifi->to_esp);
        }
        else while (count < sizeof(bytes) && wifi->tx_count != 0)
        {
            bytes[count++] = wifi->tx[wifi->tx_read];
            wifi->tx_read = (wifi->tx_read + 1) % NEXT_WIFI_TX_CAPACITY;
            --wifi->tx_count;
        }
        LeaveCriticalSection(&wifi->lock);

        if (next_wifi_stopping(wifi))
            break;
        if (reset || enabled != wifi->worker_enabled)
        {
            next_wifi_worker_reset(wifi);
            wifi->worker_enabled = enabled;
        }
        if (enabled)
        {
            if (ready)
                next_wifi_queue_text(wifi, "\r\nready\r\n");
            for (size_t i = 0; i < count && !next_wifi_stopping(wifi); ++i)
            {
                EnterCriticalSection(&wifi->lock);
                const bool stale = wifi->worker_generation != wifi->generation;
                LeaveCriticalSection(&wifi->lock);
                if (stale)
                    break;
                next_wifi_process_tx_byte(wifi, bytes[i]);
            }
            next_wifi_poll_listener(wifi);
            for (int i = 0; i < NEXT_WIFI_MAX_CONNECTIONS; ++i)
                next_wifi_poll_connection(wifi, i);
        }
        WaitForSingleObject(wifi->wake_event, count != 0 ? 0 : 5);
    }
    next_wifi_worker_reset(wifi);
    return 0;
}

NextWifi *next_wifi_create(void)
{
    WSADATA data;
    NextWifi *wifi = (NextWifi *)calloc(1, sizeof(*wifi));
    if (wifi == NULL)
        return NULL;
    InitializeCriticalSection(&wifi->lock);
    wifi->wake_event = CreateEventA(NULL, FALSE, FALSE, NULL);
    wifi->stop_event = CreateEventA(NULL, TRUE, FALSE, NULL);
    wifi->winsock_ready = WSAStartup(MAKEWORD(2, 2), &data) == 0;
    wifi->listener = INVALID_SOCKET;
    wifi->pi.listener = INVALID_SOCKET;
    wifi->pi.peer = INVALID_SOCKET;
    for (unsigned i = 0; i < NEXT_WIFI_MAX_CONNECTIONS; ++i)
        wifi->connections[i].socket = INVALID_SOCKET;
    if (wifi->wake_event == NULL || wifi->stop_event == NULL)
    {
        if (wifi->wake_event != NULL)
            CloseHandle(wifi->wake_event);
        if (wifi->stop_event != NULL)
            CloseHandle(wifi->stop_event);
        if (wifi->winsock_ready)
            WSACleanup();
        DeleteCriticalSection(&wifi->lock);
        free(wifi);
        return NULL;
    }
    const unsigned serial[] = {115200, 8, 1, 0, 0};
    memcpy(wifi->esp_uart_default, serial, sizeof(serial));
    memcpy(wifi->esp_uart, serial, sizeof(serial));
    wifi->thread = CreateThread(NULL, 0, next_wifi_thread, wifi, 0, NULL);
    if (wifi->thread == NULL)
    {
        CloseHandle(wifi->stop_event);
        CloseHandle(wifi->wake_event);
        if (wifi->winsock_ready)
            WSACleanup();
        DeleteCriticalSection(&wifi->lock);
        free(wifi);
        return NULL;
    }
    return wifi;
}

void next_wifi_destroy(NextWifi *wifi)
{
    if (wifi == NULL)
        return;
    SetEvent(wifi->stop_event);
    SetEvent(wifi->wake_event);
    WaitForSingleObject(wifi->thread, INFINITE);
    CloseHandle(wifi->thread);
    CloseHandle(wifi->stop_event);
    CloseHandle(wifi->wake_event);
    next_wifi_set_pi_listener(wifi, false, 0);
    if (wifi->winsock_ready)
        WSACleanup();
    DeleteCriticalSection(&wifi->lock);
    free(wifi);
}

static void next_wifi_pi_disconnect(NextPiUart *pi)
{
    if (pi->peer != INVALID_SOCKET)
        closesocket(pi->peer);
    pi->peer = INVALID_SOCKET;
    pi->from_host.count = pi->to_host.count = 0;
    pi->rx.count = pi->tx.count = 0;
    pi->rx_phase = pi->tx_phase = 0;
    pi->rx_overflow = pi->error_pending = pi->framing_error = false;
}

bool next_wifi_set_pi_listener(NextWifi *wifi, bool enabled, uint16_t port)
{
    if (wifi == NULL)
        return false;
    NextPiUart *pi = &wifi->pi;
    if (!enabled)
    {
        next_wifi_pi_disconnect(pi);
        if (pi->listener != INVALID_SOCKET)
            closesocket(pi->listener);
        pi->listener = INVALID_SOCKET;
        return true;
    }
    if (pi->listener != INVALID_SOCKET)
        return true;
    if (!wifi->winsock_ready)
        return false;
    SOCKET listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (listener == INVALID_SOCKET)
        return false;
    struct sockaddr_in address = {0};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    address.sin_port = htons(port);
    u_long nonblocking = 1;
    if (bind(listener, (const struct sockaddr *)&address, sizeof(address)) == SOCKET_ERROR ||
        listen(listener, 1) == SOCKET_ERROR ||
        ioctlsocket(listener, FIONBIO, &nonblocking) == SOCKET_ERROR)
    {
        closesocket(listener);
        return false;
    }
    pi->listener = listener;
    return true;
}

bool next_wifi_pi_listening(const NextWifi *wifi)
{
    return wifi != NULL && wifi->pi.listener != INVALID_SOCKET;
}

void next_wifi_redirect_esp(NextWifi *wifi, bool redirected)
{
    if (wifi) wifi->esp_redirected = redirected;
}

void next_wifi_route_pi_uart(NextWifi *wifi, bool routed)
{
    if (wifi == NULL || wifi->pi.routed == routed)
        return;
    wifi->pi.routed = routed;
    wifi->pi.from_host.count = wifi->pi.to_host.count = 0;
    wifi->pi.rx_phase = wifi->pi.tx_phase = 0;
}

/* Called by the emulator thread. A blocked or absent host never stalls the CPU. */
void next_wifi_poll_pi(NextWifi *wifi)
{
    if (!next_wifi_pi_listening(wifi))
        return;
    NextPiUart *pi = &wifi->pi;
    if (pi->peer == INVALID_SOCKET)
    {
        SOCKET peer = accept(pi->listener, NULL, NULL);
        if (peer == INVALID_SOCKET)
            return;
        u_long nonblocking = 1;
        if (ioctlsocket(peer, FIONBIO, &nonblocking) == SOCKET_ERROR)
        {
            closesocket(peer);
            return;
        }
        const int nodelay = 1;
        setsockopt(peer, IPPROTO_TCP, TCP_NODELAY, (const char *)&nodelay, sizeof(nodelay));
        pi->peer = peer;
    }

    uint8_t bytes[512];
    size_t available = NEXT_WIFI_WIRE_CAPACITY - pi->from_host.count;
    if (available > sizeof(bytes))
        available = sizeof(bytes);
    if (available != 0)
    {
        int received = recv(pi->peer, (char *)bytes, (int)available, 0);
        if (received == 0 || (received == SOCKET_ERROR && WSAGetLastError() != WSAEWOULDBLOCK))
        {
            next_wifi_pi_disconnect(pi);
            return;
        }
        if (pi->routed && !(wifi->uart_frame[1] & 0x80))
            for (int i = 0; i < received; ++i)
                next_wifi_wire_push(&pi->from_host, bytes[i]);
    }
    size_t count = NEXT_WIFI_WIRE_CAPACITY - pi->to_host.read;
    if (count > pi->to_host.count)
        count = pi->to_host.count;
    if (count != 0)
    {
        const int sent = send(pi->peer, (const char *)pi->to_host.bytes + pi->to_host.read,
                              (int)count, 0);
        if (sent > 0)
        {
            pi->to_host.read = (pi->to_host.read + sent) % NEXT_WIFI_WIRE_CAPACITY;
            pi->to_host.count -= sent;
        }
        else if (sent == SOCKET_ERROR && WSAGetLastError() != WSAEWOULDBLOCK)
            next_wifi_pi_disconnect(pi);
    }
}

/* Phase is in system clocks scaled by 115200 so automatic baud retains
   fractional clocks. One base tick always spans eight system clocks. */
static uint64_t next_uart_bit_cost(uint32_t divisor, uint32_t system_clock_hz)
{
    return divisor ? (uint64_t)divisor * 115200 : system_clock_hz;
}

static uint64_t next_uart_frame_cost(uint8_t frame, uint32_t divisor, uint32_t system_clock_hz)
{
    const unsigned bits = 7 + ((frame >> 3) & 3) + ((frame >> 2) & 1) + (frame & 1);
    return bits * next_uart_bit_cost(divisor, system_clock_hz);
}

static bool next_uart_parity(uint8_t byte, uint8_t frame)
{
    byte ^= byte >> 4;
    byte ^= byte >> 2;
    byte ^= byte >> 1;
    return ((byte & 1) != 0) != ((frame & 2) != 0);
}

static void next_pi_receive(NextPiUart *pi, uint8_t byte)
{
    if (pi->rx.count == NEXT_WIFI_RX_CAPACITY)
    {
        pi->rx_overflow = pi->error_pending = true;
        return;
    }
    const size_t index = (pi->rx.read + pi->rx.count) % NEXT_WIFI_RX_CAPACITY;
    pi->rx_after_error[index] = pi->error_pending;
    pi->error_pending = false;
    next_wifi_wire_push(&pi->rx, byte);
}

/* The machine advances the UART before each external change of level. */
void next_wifi_pi_input(NextWifi *wifi, bool rx_low, bool cts_high)
{
    if (!wifi) return;
    NextPiUart *pi = &wifi->pi;
    pi->cts_high = cts_high;
    if (pi->rx_low == rx_low) return;
    pi->rx_low = rx_low;
    pi->low_phase = 0;
    if (rx_low && !pi->rx_bit && !(wifi->uart_frame[1] & 0x80))
    {
        pi->rx_bit = 1;
        pi->rx_byte = 0;
        pi->rx_bad = false;
        pi->rx_phase = 0;
    }
}

/* Sample at bit centres, starting half a bit after the falling edge. */
static void next_pi_sample(NextPiUart *pi, uint8_t frame, uint64_t clocks)
{
    const unsigned bits = 5 + ((frame >> 3) & 3);
    const unsigned last = bits + 2 + ((frame >> 2) & 1) + (frame & 1);
    if (pi->rx_low && pi->low_phase < 20 * pi->bit_cost)
        pi->low_phase += clocks;
    pi->rx_phase += clocks;
    while (pi->rx_bit && pi->rx_phase >= pi->bit_cost * (2 * pi->rx_bit - 1) / 2)
    {
        const unsigned bit = pi->rx_bit++;
        if (bit == 1)
        {
            if (!pi->rx_low) pi->rx_bit = 0;
        }
        else if (bit <= bits + 1)
        {
            if (!pi->rx_low) pi->rx_byte |= (uint8_t)(1u << (bit - 2));
        }
        else if ((frame & 4) && bit == bits + 2)
            pi->rx_bad = next_uart_parity(pi->rx_byte, frame) != !pi->rx_low;
        else
            pi->rx_bad |= pi->rx_low;
        if (bit == last)
        {
            if (pi->rx_bad)
                pi->framing_error = pi->error_pending = true;
            else
                next_pi_receive(pi, pi->rx_byte);
            pi->rx_bit = 0;
        }
    }
    if (!pi->rx_bit) pi->rx_phase = 0;
}

/* Both the raw TCP peer and GPIO observers see the same transmitter. */
uint8_t next_wifi_pi_pins(const NextWifi *wifi, bool hat)
{
    if (!wifi) return 3;
    const NextPiUart *pi = &wifi->pi;
    const uint8_t frame = wifi->uart_frame[1];
    bool high = (frame & 0xC0) != 0x40;
    if (pi->tx.count && pi->bit_cost)
    {
        const unsigned bit = (unsigned)(pi->tx_phase / pi->bit_cost);
        const unsigned bits = 5 + ((frame >> 3) & 3);
        const uint8_t byte = pi->tx.bytes[pi->tx.read] & ((1u << bits) - 1);
        high = bit > bits || (bit && (byte & (1u << (bit - 1))));
        if ((frame & 4) && bit == bits + 1)
            high = next_uart_parity(byte, frame);
        if ((frame & 0x20) && pi->cts_high && pi->tx_phase == 0) high = true;
    }
    uint8_t pins = (high ? (hat ? 1 : 2) : 0) | (pi->rx_low ? 0 : (hat ? 2 : 1));
    if (frame & 0x20)
    {
        pins |= 0x10;
        if (pi->rx.count >= NEXT_WIFI_RX_CAPACITY * 3 / 4) pins |= 4;
        if (pi->cts_high || pi->to_host.count == NEXT_WIFI_WIRE_CAPACITY) pins |= 8;
    }
    return pins;
}

static void next_wifi_clock_pi(NextWifi *wifi, uint64_t elapsed, uint32_t system_clock_hz)
{
    NextPiUart *pi = &wifi->pi;
    pi->bit_cost = next_uart_bit_cost(wifi->uart_prescaler[1], system_clock_hz);
    if (!pi->tx.count && !pi->from_host.count && !pi->rx_bit && !pi->rx_low)
        return;
    const uint8_t frame = wifi->uart_frame[1];
    const unsigned data_bits = 5 + ((frame >> 3) & 3);
    if (frame & 0x80) return;
    const uint64_t cost = next_uart_frame_cost(frame, wifi->uart_prescaler[1], system_clock_hz);
    const uint8_t mask = (uint8_t)((1u << data_bits) - 1);
    const uint64_t clocks = elapsed * 8 * 115200;
    if (cost == 0)
        return;
    const bool flow_control = (frame & 0x20) != 0;
    const bool stalled = flow_control && pi->cts_high && !pi->tx_phase;
    if (!stalled) pi->tx_phase += clocks;
    while (pi->tx_phase >= cost && pi->tx.count != 0 &&
           pi->to_host.count < NEXT_WIFI_WIRE_CAPACITY)
    {
        const uint8_t byte = next_wifi_wire_pop(&pi->tx);
        if (pi->routed && pi->peer != INVALID_SOCKET)
            next_wifi_wire_push(&pi->to_host, byte & mask);
        pi->tx_phase -= cost;
        if (flow_control && pi->cts_high)
        {
            pi->tx_phase = 0;
            break;
        }
    }
    if (pi->tx.count == 0 || pi->to_host.count == NEXT_WIFI_WIRE_CAPACITY)
        pi->tx_phase = 0;
    if (pi->rx_bit || pi->rx_low)
    {
        next_pi_sample(pi, frame, clocks);
        return;
    }
    pi->rx_phase += clocks;
    while (pi->rx_phase >= cost && pi->from_host.count != 0 &&
           (!flow_control || pi->rx.count < NEXT_WIFI_RX_CAPACITY))
    {
        const uint8_t byte = next_wifi_wire_pop(&pi->from_host);
        next_pi_receive(pi, byte & mask);
        pi->rx_phase -= cost;
    }
    if (pi->from_host.count == 0 || (flow_control && pi->rx.count == NEXT_WIFI_RX_CAPACITY))
        pi->rx_phase = 0;
}

/* lock must be held. The two wire queues belong to the host transport. */
static void next_wifi_clear_uart(NextWifi *wifi)
{
    wifi->rx_read = 0;
    wifi->rx_write = 0;
    wifi->rx_count = 0;
    wifi->tx_read = 0;
    wifi->tx_write = 0;
    wifi->tx_count = 0;
    wifi->rx_overflow = false;
    wifi->framing_error = wifi->error_pending = false;
    wifi->rx_phase = 0;
    wifi->tx_phase = 0;
}

/* ESP8266 ROM serial monitor. Only identification is supported: never
   acknowledge flash writes or executable uploads that weren't performed. */
static void next_esp_slip_reply(NextWifi *wifi, uint8_t op, uint32_t value, uint8_t error)
{
    const uint8_t reply[] = {
        1, op, 2, 0, (uint8_t)value, (uint8_t)(value >> 8),
        (uint8_t)(value >> 16), (uint8_t)(value >> 24), error != 0, error
    };
    NextWifiWire *wire = &wifi->from_esp;
    if (NEXT_WIFI_WIRE_CAPACITY - wire->count < sizeof(reply) * 2 + 2)
        return;
    next_wifi_wire_push(wire, 0xC0);
    for (size_t i = 0; i < sizeof(reply); ++i)
    {
        if (reply[i] == 0xC0 || reply[i] == 0xDB)
        {
            next_wifi_wire_push(wire, 0xDB);
            next_wifi_wire_push(wire, reply[i] == 0xC0 ? 0xDC : 0xDD);
        }
        else
            next_wifi_wire_push(wire, reply[i]);
    }
    next_wifi_wire_push(wire, 0xC0);
}

static void next_esp_rom_packet(NextWifi *wifi)
{
    const uint8_t *p = wifi->slip;
    if (wifi->slip_size < 8 || p[0] != 0) return;
    const size_t size = p[2] | (p[3] << 8);
    if (size + 8 != wifi->slip_size)
    {
        next_esp_slip_reply(wifi, p[1], 0, 5);
        return;
    }
    if (p[1] == 8 && size == 36 && !memcmp(p + 8, "\x07\x07\x12\x20", 4))
    {
        for (size_t i = 12; i < 44; ++i)
            if (p[i] != 0x55) return;
        for (unsigned i = 0; i < 8; ++i)
            next_esp_slip_reply(wifi, 8, 0x20120707, 0);
    }
    else if (p[1] == 10 && size == 4 && !memcmp(p + 8, "\x00\x10\x00\x40", 4))
        next_esp_slip_reply(wifi, 10, 0xFFF0C101, 0);
    else
        next_esp_slip_reply(wifi, p[1], 0, 5);
}

static void next_esp_rom_byte(NextWifi *wifi, uint8_t byte)
{
    if (byte == 0xC0)
    {
        if (wifi->slip_active && !wifi->slip_escape)
            next_esp_rom_packet(wifi);
        wifi->slip_active = true;
        wifi->slip_escape = false;
        wifi->slip_size = 0;
        return;
    }
    if (!wifi->slip_active) return;
    if (wifi->slip_escape)
    {
        if (byte != 0xDC && byte != 0xDD)
        {
            wifi->slip_active = false;
            return;
        }
        byte = byte == 0xDC ? 0xC0 : 0xDB;
        wifi->slip_escape = false;
    }
    else if (byte == 0xDB)
    {
        wifi->slip_escape = true;
        return;
    }
    if (wifi->slip_size < sizeof(wifi->slip))
        wifi->slip[wifi->slip_size++] = byte;
    else
    {
        next_esp_slip_reply(wifi, wifi->slip[1], 0, 5);
        wifi->slip_active = false;
    }
}

void next_wifi_advance(NextWifi *wifi, uint64_t ticks, uint32_t system_clock_hz)
{
    if (wifi == NULL)
        return;

    EnterCriticalSection(&wifi->lock);
    const uint64_t elapsed = wifi->uart_clocked && ticks >= wifi->uart_ticks ?
                             ticks - wifi->uart_ticks : 0;
    wifi->uart_clocked = true;
    wifi->uart_ticks = ticks;
    next_wifi_clock_pi(wifi, elapsed, system_clock_hz);

    const uint8_t frame = wifi->uart_frame[0];
    const unsigned data_bits = 5 + ((frame >> 3) & 3);
    const uint32_t divisor = wifi->uart_prescaler[0];
    const uint64_t frame_cost = next_uart_frame_cost(frame, divisor, system_clock_hz);
    const unsigned *serial = wifi->esp_uart;
    const uint64_t baud = divisor ? system_clock_hz / divisor : 115200;
    const uint64_t delta = baud > serial[0] ? baud - serial[0] : serial[0] - baud;
    /* Byte-level receiver: allow 3% drift for rounded FPGA divisors. */
    const unsigned parity = (frame & 4) ? ((frame & 2) ? 1 : 2) : 0;
    const bool compatible = wifi->esp_bootloader ? (frame & 0x1D) == 0x18 :
        delta * 100 <= 3u * serial[0] && data_bits == serial[1] &&
        parity == serial[3] && serial[2] == ((frame & 1) ? 3u : 1u);
    const unsigned half_bits = 2 * (1 + serial[1] + (serial[3] != 0)) + serial[2] + 1;
    const uint64_t rx_cost = wifi->esp_bootloader ? frame_cost : (uint64_t)system_clock_hz * 57600 * half_bits / serial[0];
    const uint64_t clocks = elapsed * 8 * 115200;
    const uint8_t mask = (uint8_t)((1u << data_bits) - 1);
    const size_t queued = wifi->to_esp.count;
    const size_t incoming = wifi->from_esp.count;
    if (wifi->enabled && !wifi->esp_held && frame_cost && rx_cost && elapsed)
    {
        if (!(frame & 0x80) && wifi->tx_count != 0 && wifi->to_esp.count < NEXT_WIFI_WIRE_CAPACITY)
        {
            wifi->tx_phase += clocks;
            while (wifi->tx_phase >= frame_cost && wifi->tx_count != 0 &&
                   wifi->to_esp.count < NEXT_WIFI_WIRE_CAPACITY)
            {
                if (compatible && wifi->esp_bootloader && !wifi->esp_redirected)
                    next_esp_rom_byte(wifi, wifi->tx[wifi->tx_read]);
                else if (compatible && !wifi->esp_redirected)
                    next_wifi_wire_push(&wifi->to_esp, wifi->tx[wifi->tx_read] & mask);
                wifi->tx_read = (wifi->tx_read + 1) % NEXT_WIFI_TX_CAPACITY;
                --wifi->tx_count;
                wifi->tx_phase -= frame_cost;
            }
        }
        if (wifi->tx_count == 0 || wifi->to_esp.count == NEXT_WIFI_WIRE_CAPACITY)
            wifi->tx_phase = 0;

        /* The onboard ESP has no flow-control handshake with the FPGA. */
        if (incoming)
        {
            wifi->rx_phase += clocks;
            size_t remaining = incoming;
            while (wifi->rx_phase >= rx_cost && remaining != 0)
            {
                const uint8_t byte = next_wifi_wire_pop(&wifi->from_esp);
                --remaining;
                wifi->rx_phase -= rx_cost;
                if ((frame & 0x80) || wifi->esp_redirected)
                    continue;
                if (!compatible)
                    wifi->framing_error = wifi->error_pending = true;
                else if (wifi->rx_count == NEXT_WIFI_RX_CAPACITY)
                    wifi->rx_overflow = wifi->error_pending = true;
                else
                {
                    wifi->rx_after_error[wifi->rx_write] = wifi->error_pending;
                    wifi->error_pending = false;
                    wifi->rx[wifi->rx_write] = byte & mask;
                    wifi->rx_write = (wifi->rx_write + 1) % NEXT_WIFI_RX_CAPACITY;
                    ++wifi->rx_count;
                }
            }
        }
        if (wifi->from_esp.count == 0)
            wifi->rx_phase = 0;
    }
    const bool transmitted = wifi->to_esp.count != queued;
    LeaveCriticalSection(&wifi->lock);
    if (transmitted)
        SetEvent(wifi->wake_event);
}

/* NR02 resets only the ESP. Sample its boot strap when reset is released. */
void next_wifi_esp_reset(NextWifi *wifi, bool held, bool bootloader)
{
    if (!wifi) return;
    EnterCriticalSection(&wifi->lock);
    if (held != wifi->esp_held)
    {
        wifi->slip_active = false;
        wifi->esp_held = held;
        wifi->esp_bootloader = !held && bootloader;
        wifi->announce_ready = !held && !bootloader;
        ++wifi->generation;
        wifi->reset_requested = true;
        wifi->from_esp.count = wifi->to_esp.count = 0;
        next_wifi_clear_uart(wifi);
        SetEvent(wifi->wake_event);
    }
    LeaveCriticalSection(&wifi->lock);
}

void next_wifi_reset(NextWifi *wifi)
{
    if (wifi == NULL)
        return;
    EnterCriticalSection(&wifi->lock);
    next_wifi_clear_uart(wifi);
    wifi->from_esp.count = 0;
    wifi->to_esp.count = 0;
    wifi->pi.rx.count = wifi->pi.tx.count = 0;
    wifi->pi.from_host.count = wifi->pi.to_host.count = 0;
    wifi->pi.rx_phase = wifi->pi.tx_phase = 0;
    wifi->pi.rx_overflow = wifi->pi.framing_error = wifi->pi.error_pending = false;
    wifi->pi.rx_bit = 0;
    wifi->pi.low_phase = 0;
    wifi->uart_control = 0;
    wifi->esp_held = wifi->esp_bootloader = wifi->announce_ready = false;
    wifi->esp_redirected = wifi->slip_active = false;
    wifi->pi.rx_low = wifi->pi.cts_high = false;
    ++wifi->generation;
    for (unsigned i = 0; i < 2; ++i)
    {
        wifi->uart_frame[i] = 0x18;
        wifi->uart_prescaler[i] = 0;
    }
    wifi->reset_requested = true;
    LeaveCriticalSection(&wifi->lock);
    SetEvent(wifi->wake_event);
}

void next_wifi_set_enabled(NextWifi *wifi, bool enabled)
{
    if (wifi == NULL)
        return;
    EnterCriticalSection(&wifi->lock);
    wifi->enabled = enabled;
    ++wifi->generation;
    wifi->reset_requested = true;
    next_wifi_clear_uart(wifi);
    wifi->from_esp.count = 0;
    wifi->to_esp.count = 0;
    LeaveCriticalSection(&wifi->lock);
    SetEvent(wifi->wake_event);
}

void next_wifi_inspect(NextWifi *wifi, NextUartInfo *info)
{
    EnterCriticalSection(&wifi->lock);
    memcpy(info->config.divisor, wifi->uart_prescaler, sizeof(info->config.divisor));
    memcpy(info->config.frame, wifi->uart_frame, sizeof(info->config.frame));
    info->config.control = wifi->uart_control;
    info->rx[0] = (unsigned)wifi->rx_count;
    info->rx[1] = (unsigned)wifi->pi.rx.count;
    info->tx[0] = (unsigned)wifi->tx_count;
    info->tx[1] = (unsigned)wifi->pi.tx.count;
    info->network = wifi->enabled;
    info->esp_reset = wifi->esp_held;
    info->bootloader = wifi->esp_bootloader;
    info->listening = wifi->pi.listener != INVALID_SOCKET;
    info->connected = wifi->pi.peer != INVALID_SOCKET;
    info->routed = wifi->pi.routed;
    LeaveCriticalSection(&wifi->lock);
}

void next_wifi_restore_config(NextWifi *wifi, const NextUartState *config)
{
    next_wifi_reset(wifi);
    next_wifi_pi_disconnect(&wifi->pi);
    EnterCriticalSection(&wifi->lock);
    memcpy(wifi->uart_prescaler, config->divisor, sizeof(config->divisor));
    memcpy(wifi->uart_frame, config->frame, sizeof(config->frame));
    wifi->uart_control = config->control;
    LeaveCriticalSection(&wifi->lock);
}

bool next_wifi_is_enabled(NextWifi *wifi)
{
    bool enabled;
    if (wifi == NULL)
        return false;
    EnterCriticalSection(&wifi->lock);
    enabled = wifi->enabled;
    LeaveCriticalSection(&wifi->lock);
    return enabled;
}

uint8_t next_wifi_interrupt_status(NextWifi *wifi)
{
    if (wifi == NULL)
        return 0;
    EnterCriticalSection(&wifi->lock);
    const uint8_t status = (wifi->rx_count != 0 ? 1 : 0) |
                           (wifi->rx_count >= NEXT_WIFI_RX_CAPACITY * 3 / 4 ? 2 : 0) |
                           (wifi->tx_count == 0 ? 4 : 0) |
                           (wifi->pi.rx.count != 0 ? 0x10 : 0) |
                           (wifi->pi.rx.count >= NEXT_WIFI_RX_CAPACITY * 3 / 4 ? 0x20 : 0) |
                           (wifi->pi.tx.count == 0 ? 0x40 : 0);
    LeaveCriticalSection(&wifi->lock);
    return status;
}

uint8_t next_wifi_read_status(NextWifi *wifi)
{
    uint8_t status = 0x10;
    if (wifi == NULL)
        return 0;
    EnterCriticalSection(&wifi->lock);
    if ((wifi->uart_control & 0x40) != 0)
    {
        NextPiUart *pi = &wifi->pi;
        status = (pi->rx.count != 0 ? 1 : 0) |
                 (pi->tx.count == NEXT_WIFI_TX_CAPACITY ? 2 : 0) |
                 (pi->rx_overflow ? 4 : 0) |
                 (pi->rx.count >= NEXT_WIFI_RX_CAPACITY * 3 / 4 ? 8 : 0) |
                 (pi->tx.count == 0 ? 0x10 : 0);
        if (pi->bit_cost && pi->low_phase >= pi->bit_cost * 20) status |= 0x80;
        if (pi->framing_error) status |= 0x40;
        if (pi->rx.count && pi->rx_after_error[pi->rx.read % NEXT_WIFI_RX_CAPACITY]) status |= 0x20;
        pi->rx_overflow = pi->framing_error = false;
        LeaveCriticalSection(&wifi->lock);
        return status;
    }
    if (wifi->framing_error)
        status |= 0x40;
    wifi->framing_error = false;
    if (wifi->rx_count != 0)
        status |= wifi->rx_after_error[wifi->rx_read] ? 0x21 : 0x01;
    if (wifi->tx_count == NEXT_WIFI_TX_CAPACITY)
        status |= 0x02;
    if (wifi->rx_overflow)
        status |= 0x04;
    if (wifi->rx_count >= NEXT_WIFI_RX_CAPACITY * 3 / 4)
        status |= 0x08;
    if (wifi->tx_count != 0)
        status &= (uint8_t)~0x10;
    wifi->rx_overflow = false;
    LeaveCriticalSection(&wifi->lock);
    return status;
}

uint8_t next_wifi_read_rx(NextWifi *wifi)
{
    uint8_t value = 0;
    if (wifi == NULL)
        return 0;
    EnterCriticalSection(&wifi->lock);
    if ((wifi->uart_control & 0x40) != 0)
    {
        if (wifi->pi.rx.count != 0)
            value = next_wifi_wire_pop(&wifi->pi.rx);
    }
    else if (wifi->enabled && wifi->rx_count != 0)
    {
        value = wifi->rx[wifi->rx_read];
        wifi->rx_read = (wifi->rx_read + 1) % NEXT_WIFI_RX_CAPACITY;
        --wifi->rx_count;
    }
    LeaveCriticalSection(&wifi->lock);
    SetEvent(wifi->wake_event);
    return value;
}

void next_wifi_write_tx(NextWifi *wifi, uint8_t value)
{
    if (wifi == NULL)
        return;
    EnterCriticalSection(&wifi->lock);
    const unsigned selected = (wifi->uart_control >> 6) & 1;
    const uint8_t frame = wifi->uart_frame[selected];
    const bool idle = selected ? wifi->pi.tx.count == 0 : wifi->tx_count == 0;
    if ((frame & 0x80) || ((frame & 0x40) && idle))
    {
        LeaveCriticalSection(&wifi->lock);
        return;
    }
    if (selected)
    {
        if (wifi->pi.tx.count < NEXT_WIFI_TX_CAPACITY)
            next_wifi_wire_push(&wifi->pi.tx, value);
    }
    else if (wifi->enabled && !wifi->esp_held && wifi->tx_count < NEXT_WIFI_TX_CAPACITY)
    {
        wifi->tx[wifi->tx_write] = value;
        wifi->tx_write = (wifi->tx_write + 1) % NEXT_WIFI_TX_CAPACITY;
        ++wifi->tx_count;
    }
    LeaveCriticalSection(&wifi->lock);
    SetEvent(wifi->wake_event);
}

uint8_t next_wifi_read_control(NextWifi *wifi)
{
    uint8_t value = 0;
    if (wifi == NULL)
        return 0;
    EnterCriticalSection(&wifi->lock);
    value = (uint8_t)((wifi->uart_control & 0xF8) |
                      (wifi->uart_prescaler[(wifi->uart_control >> 6) & 1] >> 14));
    LeaveCriticalSection(&wifi->lock);
    return value;
}

void next_wifi_write_control(NextWifi *wifi, uint8_t value)
{
    if (wifi == NULL)
        return;
    EnterCriticalSection(&wifi->lock);
    wifi->uart_control = value;
    if ((value & 0x10) != 0)
    {
        uint32_t *divisor = &wifi->uart_prescaler[(value >> 6) & 1];
        *divisor = (*divisor & 0x3FFFu) | ((uint32_t)(value & 0x07) << 14);
    }
    LeaveCriticalSection(&wifi->lock);
}

void next_wifi_write_prescaler(NextWifi *wifi, uint8_t value)
{
    if (wifi == NULL)
        return;
    EnterCriticalSection(&wifi->lock);
    uint32_t *divisor = &wifi->uart_prescaler[(wifi->uart_control >> 6) & 1];
    const unsigned shift = (value & 0x80) != 0 ? 7 : 0;
    *divisor = (*divisor & ~(0x7Fu << shift)) | ((uint32_t)(value & 0x7F) << shift);
    LeaveCriticalSection(&wifi->lock);
}

uint8_t next_wifi_read_frame(NextWifi *wifi)
{
    uint8_t value = 0x18;
    if (wifi == NULL)
        return value;
    EnterCriticalSection(&wifi->lock);
    value = wifi->uart_frame[(wifi->uart_control >> 6) & 1];
    LeaveCriticalSection(&wifi->lock);
    return value;
}

void next_wifi_write_frame(NextWifi *wifi, uint8_t value)
{
    if (wifi == NULL)
        return;
    EnterCriticalSection(&wifi->lock);
    const unsigned uart = (wifi->uart_control >> 6) & 1;
    wifi->uart_frame[uart] = value;
    if (uart == 0 && (value & 0x80) != 0)
        next_wifi_clear_uart(wifi);
    if (uart == 1 && (value & 0x80) != 0)
    {
        wifi->pi.from_host.count = 0;
        wifi->pi.rx.count = wifi->pi.tx.count = 0;
        wifi->pi.rx_phase = wifi->pi.tx_phase = 0;
        wifi->pi.rx_overflow = wifi->pi.framing_error = wifi->pi.error_pending = false;
        wifi->pi.rx_bit = 0;
        wifi->pi.low_phase = 0;
    }
    LeaveCriticalSection(&wifi->lock);
}
