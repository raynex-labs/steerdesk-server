# Native Windows x64 Deployment (No Docker)

[中文](WINDOWS.md)

The Windows package includes WSS signaling, the HTTPS status endpoint, and the admin dashboard. When the two peers can connect directly, run `steerdesk_server.exe` directly. When a relay is needed, run native Coturn on the same Windows host or use an existing TURN node. Verified on Windows 11 x64; the minimum compatible Windows Server release still needs confirmation on those systems.

## Step 1: Extract and prepare certificates

Get the package from a Release containing `steerdesk_server-windows-x64.zip`, the matching Windows CI artifact, or build from source per the end of this guide. The PowerShell examples assume the ZIP is in the current directory and target a **new empty directory** — tighten its permissions first, since the server private key, database, and relay configuration all live there. The example grants the current account, SYSTEM, and local administrators:

```powershell
$dir = 'C:\SteerDeskServer'
New-Item -ItemType Directory -Path $dir -ErrorAction Stop | Out-Null
$sid = [Security.Principal.WindowsIdentity]::GetCurrent().User.Value
icacls $dir /inheritance:r /grant:r "*${sid}:(OI)(CI)F" '*S-1-5-18:(OI)(CI)F' '*S-1-5-32-544:(OI)(CI)F'
if ($LASTEXITCODE) { throw 'Failed to set directory permissions' }
Expand-Archive -LiteralPath .\steerdesk_server-windows-x64.zip -DestinationPath $dir
Set-Location $dir
```

Pick one certificate option:

- **Domain**: create the `certs` subdirectory and place the PEM chain covering the signaling domain and the passphrase-free PEM key at `certs\steerdesk.hrids.com_bundle.crt` and `certs\steerdesk.hrids.com.key`. The file names are fixed; the domain is your choice.
- **IP**: replace the example IP with the address both peers actually reach, and run the bundled script on a host with Git for Windows. Alternatively generate with Bash + OpenSSL on another machine and place the three files into the server's `certs`. A normal deployment needs only the extracted package and certificates.

```powershell
$serverIP = '203.0.113.10'
if (Test-Path .\certs) { throw 'Keep existing certificates or use a new directory' }
& "$env:ProgramFiles\Git\bin\bash.exe" ./generate_certs.sh $serverIP certs
if ($LASTEXITCODE) { throw 'Certificate generation failed' }
```

With a self-signed certificate, distribute only `steerdesk.hrids.com_root.crt` and import it into the clients' running-account trust stores. For the current Windows user: `certutil -user -addstore Root .\steerdesk.hrids.com_root.crt`; clients running as a system service import into the machine store from an elevated terminal (without `-user`).

## Step 2: Start and verify signaling

Run `.\steerdesk_server.exe 9090` in the extracted directory, or create a task that starts it.

To enable the dashboard, set the following in the same PowerShell window before starting, then open `https://your-host:9090/admin` — the service reads its process environment directly. For a [separate admin port](ADMIN_EN.md#separate-port) also set `$env:STEERDESK_ADMIN_PORT = '9100'` (loopback-only by default).

```powershell
$env:ADMIN_USERNAME = 'admin'
$env:ADMIN_PASSWORD = ([PSCredential]::new('admin', (Read-Host 'Admin password' -AsSecureString))).GetNetworkCredential().Password
```

```powershell
.\steerdesk_server.exe 9090
```

Default port: TCP 9090. The program always reads `certs\` and `admin\` next to the exe and creates `db\steerdesk-server.db` and `logs\` there. Keep the window open; Ctrl+C stops it cleanly. Verify from another PowerShell window. The example maps the certificate IP to loopback for local TLS validation (use your certificate's IP). The generated private CA offers no revocation service, so the example lets Schannel continue when revocation info is unavailable while still validating the chain and address:

```powershell
Set-Location C:\SteerDeskServer
$serverIP = '203.0.113.10'
curl.exe --fail --retry 5 --retry-connrefused --ssl-revoke-best-effort --cacert .\certs\steerdesk.hrids.com_root.crt --connect-to "${serverIP}:9090:127.0.0.1:9090" "https://${serverIP}:9090/stats"
```

With a trusted domain certificate open `https://your-domain:9090/stats` directly; success returns JSON containing `online_device_count`. Open TCP 9090 in Windows Firewall and cloud security groups for the clients that need access. Configure the same host and port under **Settings → General → Self-Hosted Config** on both controller and controlled peer, enable, and save.

With an existing Nginx, point an HTTPS upstream that supports WebSocket upgrade at this service and give clients the proxy's domain and port. TCP 443 can carry both WSS and the dashboard; relay ports are covered next.

## Step 3: Enable Coturn when direct connection fails

The example uses the official Windows x64 build of Coturn **4.19.2**: download `coturn_msvc-v143-x64-OFF` from [that version's MSVC build](https://github.com/coturn/coturn/actions/runs/43912376384), extract the contained `coturn_windows_msvc.zip` to `C:\SteerDeskServer\coturn`, keeping the DLLs in `bin`. If the artifact expires, compile it yourself following [that tag's build commands](https://github.com/coturn/coturn/blob/4.19.2/.github/workflows/msvc.yml). With an existing Coturn, only the signaling environment variables below are needed.

For a first deployment, generate the shared secret and Coturn configuration inside the restricted install directory: `$publicIP` is the public IPv4 clients can reach, `$localIP` the machine's NIC IPv4 (identical when the public IP sits directly on the NIC):

```powershell
Set-Location C:\SteerDeskServer
$publicIP = '203.0.113.10'
$localIP = '192.168.1.10'
if (Test-Path .\turnserver.conf) { throw 'Keep the existing TURN configuration and secret' }
$bytes = New-Object byte[] 32
$rng = [Security.Cryptography.RandomNumberGenerator]::Create()
try { $rng.GetBytes($bytes) } finally { $rng.Dispose() }
$secret = [BitConverter]::ToString($bytes).Replace('-', '')
$template = Get-Content .\turnserver.conf.example -Raw
$template.Replace('PUBLIC_IP', $publicIP).Replace('LOCAL_IP', $localIP).Replace('SHARED_SECRET', $secret) | Set-Content .\turnserver.conf -Encoding ascii
.\coturn\bin\turnserver.exe -c turnserver.conf
```

Keep the Coturn window open; stop the original signaling process with Ctrl+C in its PowerShell window, set the variables, and start again. Both processes share the same secret; clients receive their credentials from the signaling service:

```powershell
$env:COTURN_PUBLIC_HOST = '203.0.113.10'
$env:COTURN_PORT = '3478'
$env:COTURN_AUTH_SECRET = ((Select-String '^static-auth-secret=(.+)$' .\turnserver.conf).Matches[0].Groups[1].Value)
.\steerdesk_server.exe 9090
```

Open Coturn's **3478/TCP, 3478/UDP, and 50000–60000/UDP** in the firewall, security groups, and NAT; NAT must preserve relay port numbers. Establish a remote session between two networks that cannot connect directly; a `relay` candidate pair in WebRTC confirms the relay works.

Troubleshooting: for Coturn bind error 10013 or relay-port allocation failures, check Windows reserved ranges with `netsh interface ipv4 show excludedportrange protocol=udp`, pick enough free ports for `min-port`–`max-port`, and adjust firewall and NAT accordingly.

## Persistence, upgrades, and building from source

- **Auto-start**: in Task Scheduler, create an "At system startup" task with a dedicated account, "Run whether user is logged on or not", and no run-duration limit. Program: `steerdesk_server.exe`, argument: the port, start-in: the install directory. For Coturn, create a separate task with start-in set to the configuration directory and the argument `-c turnserver.conf`. Note Coturn 4.19.2 did not recognize absolute drive-letter config paths in testing and fell back to the default configuration. Configure persistent environment variables for the service account, or set them in a startup script readable only by that account and administrators; `$env:` values from an interactive PowerShell apply only to that process and its children.
- **Upgrades**: stop the instance, back up the entire `db\`, `certs\`, and relay configuration, replace the exe and the matching `admin\`, then check `logs\`, `/stats`, and one client connection.
- **Source build**: requires the Visual Studio 2022 C++ toolchain, Windows SDK, Git, and Xmake 3.1.1. Run from the repository root in PowerShell; the archive lands in `build\steerdesk_server-windows-x64.zip`.

```powershell
xmake f -p windows -a x64 -m release --runtimes=MT -y
xmake b -y steerdesk_server
python -m pip install pyinstaller==6.16.0 pywin32==311
.\windows\package.ps1
```
