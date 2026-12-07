param([Parameter(Mandatory)][string]$TestExe)

$ErrorActionPreference = 'Stop'
$TestExe = (Resolve-Path -LiteralPath $TestExe).Path
$rootPath = Join-Path (Split-Path -Parent $TestExe) ('localhost-' + [guid]::NewGuid() + '.cer')
$rsa = [System.Security.Cryptography.RSA]::Create(2048)
$certificate = $null

try {
    $request = [System.Security.Cryptography.X509Certificates.CertificateRequest]::new(
        'CN=localhost', $rsa, [System.Security.Cryptography.HashAlgorithmName]::SHA256,
        [System.Security.Cryptography.RSASignaturePadding]::Pkcs1)
    $names = [System.Security.Cryptography.X509Certificates.SubjectAlternativeNameBuilder]::new()
    $names.AddDnsName('localhost')
    $request.CertificateExtensions.Add($names.Build())
    $request.CertificateExtensions.Add(
        [System.Security.Cryptography.X509Certificates.X509BasicConstraintsExtension]::new(
            $true, $false, 0, $true))
    $now = [DateTimeOffset]::UtcNow
    $generated = $request.CreateSelfSigned($now.AddDays(-1), $now.AddDays(1))
    try {
        $password = [guid]::NewGuid().ToString()
        $pfx = $generated.Export(
            [System.Security.Cryptography.X509Certificates.X509ContentType]::Pfx, $password)
        $certificate = [System.Security.Cryptography.X509Certificates.X509Certificate2]::new(
            $pfx, $password, [System.Security.Cryptography.X509Certificates.X509KeyStorageFlags]::UserKeySet)
    } finally {
        $generated.Dispose()
    }
    [IO.File]::WriteAllBytes($rootPath, $certificate.RawData)

    foreach ($scenario in 'trusted', 'mismatch', 'untrusted', 'stalled') {
        $listener = [Net.Sockets.TcpListener]::new([Net.IPAddress]::Loopback, 0)
        $process = $client = $stream = $null
        try {
            $listener.Start()
            $accept = $listener.AcceptTcpClientAsync()
            $info = [Diagnostics.ProcessStartInfo]::new(
                $TestExe, ('{0} {1} "{2}"' -f $scenario, $listener.LocalEndpoint.Port, $rootPath))
            $info.UseShellExecute = $false
            $info.CreateNoWindow = $true
            $info.RedirectStandardError = $true
            $process = [Diagnostics.Process]::Start($info)
            if (!$accept.Wait(5000)) {
                throw "The client did not connect during the $scenario test."
            }
            $client = $accept.Result
            $client.ReceiveTimeout = 5000
            $client.SendTimeout = 5000
            if ($scenario -eq 'stalled') {
                if ($client.GetStream().ReadByte() -ne 22) {
                    throw 'The stalled server did not receive a TLS handshake record.'
                }
            } else {
                $stream = [Net.Security.SslStream]::new($client.GetStream())
                try {
                    $stream.AuthenticateAsServer($certificate, $false,
                        [Security.Authentication.SslProtocols]::Tls12, $false)
                } catch {
                    if ($scenario -eq 'trusted') { throw }
                }
                if ($scenario -eq 'trusted') {
                    $requestBytes = New-Object byte[] 4
                    for ($read = 0; $read -lt $requestBytes.Length; $read += $count) {
                        $count = $stream.Read($requestBytes, $read, $requestBytes.Length - $read)
                        if ($count -eq 0) { throw 'TLS client closed before sending its payload.' }
                    }
                    if ([Text.Encoding]::ASCII.GetString($requestBytes) -cne 'ping') {
                        throw 'Unexpected TLS client payload.'
                    }
                    $reply = [Text.Encoding]::ASCII.GetBytes('pong')
                    $stream.Write($reply, 0, $reply.Length)
                }
            }
            if (!$process.WaitForExit(6000) -or $process.ExitCode -ne 0) {
                throw "The TLS $scenario test failed."
            }
            Write-Output "TLS $scenario test passed."
        } finally {
            if ($null -ne $stream) { $stream.Dispose() }
            if ($null -ne $client) { $client.Dispose() }
            $listener.Stop()
            if ($null -ne $process) {
                if (!$process.HasExited) { $process.Kill() }
                $diagnostics = $process.StandardError.ReadToEnd()
                if ($diagnostics) { [Console]::Error.Write($diagnostics) }
                $process.Dispose()
            }
        }
    }
} finally {
    if (Test-Path -LiteralPath $rootPath) { Remove-Item -LiteralPath $rootPath }
    if ($null -ne $certificate) { $certificate.Dispose() }
    $rsa.Dispose()
}
