#include <winsock2.h>
#include <windows.h>
#define SECURITY_WIN32
#include <security.h>
#include <schannel.h>
#include <wincrypt.h>

#include <stdio.h>
#include <string.h>

#include "next_wifi.h"

static HCERTSTORE test_roots;
static DWORD peer_policy_error;

bool next_wifi_test_custom_trust(void)
{
    return test_roots != NULL;
}

bool next_wifi_test_verify_peer(CtxtHandle *context, const char *host)
{
    PCCERT_CONTEXT peer = NULL;
    HCERTCHAINENGINE engine = NULL;
    PCCERT_CHAIN_CONTEXT chain = NULL;
    CERT_CHAIN_ENGINE_CONFIG config = {sizeof(config)};
    CERT_CHAIN_PARA params = {sizeof(params)};
    CERT_CHAIN_POLICY_PARA policy = {sizeof(policy)};
    CERT_CHAIN_POLICY_STATUS status = {sizeof(status)};
    SSL_EXTRA_CERT_CHAIN_POLICY_PARA ssl = {sizeof(ssl)};
    wchar_t name[256];

    config.hExclusiveRoot = test_roots;
    ssl.dwAuthType = AUTHTYPE_SERVER;
    ssl.pwszServerName = name;
    policy.pvExtraPolicyPara = &ssl;
    peer_policy_error = ERROR_INVALID_DATA;
    if (MultiByteToWideChar(CP_ACP, 0, host, -1, name, _countof(name)) &&
        QueryContextAttributesA(context, SECPKG_ATTR_REMOTE_CERT_CONTEXT, &peer) == SEC_E_OK &&
        CertCreateCertificateChainEngine(&config, &engine) &&
        CertGetCertificateChain(engine, peer, NULL, peer->hCertStore, &params,
                                CERT_CHAIN_CACHE_ONLY_URL_RETRIEVAL, NULL, &chain) &&
        CertVerifyCertificateChainPolicy(CERT_CHAIN_POLICY_SSL, chain, &policy, &status))
        peer_policy_error = status.dwError;

    if (chain != NULL)
        CertFreeCertificateChain(chain);
    if (engine != NULL)
        CertFreeCertificateChainEngine(engine);
    if (peer != NULL)
        CertFreeCertificateContext(peer);
    return peer_policy_error == 0;
}

static bool load_root(const char *path)
{
    uint8_t data[4096];
    FILE *file = fopen(path, "rb");
    if (file == NULL)
        return false;
    const size_t count = fread(data, 1, sizeof(data), file);
    const bool read_ok = feof(file) && !ferror(file);
    fclose(file);
    test_roots = CertOpenStore(CERT_STORE_PROV_MEMORY, 0, 0, 0, NULL);
    return read_ok && test_roots != NULL &&
           CertAddEncodedCertificateToStore(test_roots, X509_ASN_ENCODING, data, (DWORD)count,
                                            CERT_STORE_ADD_NEW, NULL);
}

static void write_text(NextWifi *wifi, const char *text)
{
    while (*text != '\0')
        next_wifi_write_tx(wifi, (uint8_t)*text++);
}

static bool wait_for_text(NextWifi *wifi, const char *expected)
{
    char response[1024] = {0};
    size_t size = 0;
    const uint64_t deadline = GetTickCount64() + 4000;
    while (GetTickCount64() < deadline && size + 1 < sizeof(response))
    {
        if ((next_wifi_read_status(wifi) & 1) == 0)
        {
            Sleep(1);
            continue;
        }
        response[size++] = (char)next_wifi_read_rx(wifi);
        if (strstr(response, expected) != NULL)
            return true;
        if (strcmp(expected, "ERROR\r\n") != 0 && strstr(response, "ERROR\r\n") != NULL)
            break;
    }
    fprintf(stderr, "Expected %s, received %s\n", expected, response);
    return false;
}

int main(int argc, char **argv)
{
    if (argc != 4)
        return 1;
    const char *scenario = argv[1];
    const bool stalled = strcmp(scenario, "stalled") == 0;
    const bool trusted = strcmp(scenario, "trusted") == 0;
    const bool mismatch = strcmp(scenario, "mismatch") == 0;
    bool passed = false;
    NextWifi *wifi = NULL;
    char command[64];

    if ((trusted || mismatch) && !load_root(argv[3]))
        goto done;
    wifi = next_wifi_create();
    if (wifi == NULL)
        goto done;
    next_wifi_set_enabled(wifi, true);
    write_text(wifi, "ATE0\r\n");
    if (!wait_for_text(wifi, "OK\r\n"))
        goto done;
    write_text(wifi, mismatch ? "AT+CIPSSLSNI=\"wrong.invalid\"\r\n" :
                               "AT+CIPSSLSNI=\"localhost\"\r\n");
    if (!wait_for_text(wifi, "OK\r\n"))
        goto done;
    if (trusted)
    {
        /* Offer ALPN protocols: the loopback server selects none, which
           must still complete the handshake (offer must not break it). */
        write_text(wifi, "AT+CIPSSLCALPN=2,\"h2\",\"http/1.1\"\r\n");
        if (!wait_for_text(wifi, "OK\r\n"))
            goto done;
    }
    snprintf(command, sizeof(command), "AT+CIPSTART=\"SSL\",\"127.0.0.1\",%s\r\n", argv[2]);
    write_text(wifi, command);
    if (stalled)
    {
        Sleep(300);
        const uint64_t start = GetTickCount64();
        next_wifi_destroy(wifi);
        wifi = NULL;
        passed = GetTickCount64() - start < 1000;
    }
    else if (trusted)
    {
        if (!wait_for_text(wifi, "OK\r\n"))
            goto done;
        write_text(wifi, "AT+CIPSEND=4\r\n");
        if (!wait_for_text(wifi, ">"))
            goto done;
        write_text(wifi, "ping");
        passed = wait_for_text(wifi, "+IPD,4:pong");
    }
    else
    {
        passed = wait_for_text(wifi, "ERROR\r\n");
    }

done:
    next_wifi_destroy(wifi);
    if (mismatch)
        passed = passed && peer_policy_error == (DWORD)CERT_E_CN_NO_MATCH;
    if (test_roots != NULL)
        CertCloseStore(test_roots, 0);
    if (!passed)
        fprintf(stderr, "FAIL: TLS %s (policy status 0x%08lx)\n", scenario, peer_policy_error);
    return !passed;
}
