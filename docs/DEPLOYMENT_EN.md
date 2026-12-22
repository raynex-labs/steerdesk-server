# Deployment Guide

[Back to project home](../README.md) · [中文](DEPLOYMENT.md)

This guide covers the full Docker Compose deployment flow, certificates and client setup, the public status endpoint, and building from source. For native Linux (systemd) see [NATIVE_EN.md](NATIVE_EN.md); for Windows x64 see [WINDOWS_EN.md](WINDOWS_EN.md).

**Contents**: [Compose deployment](#compose) · [Custom ICE endpoints](#ice) · [Certificates and clients](#clients) · [Status endpoint](#stats) · [Build from source](#build)

<a id="compose"></a>

## Compose deployment

### Prerequisites

- A Linux amd64 / arm64 host with Docker Engine and the Compose plugin (`docker compose version` must run); the bundled installer additionally needs systemd and Python 3.8+.
- Download `steerdesk-compose.zip` from the [Releases page](https://github.com/raynex-labs/steerdesk-server/releases) and extract it into a deployment directory writable only by trusted host administrators.
- Compose uses host networking. `INTERNAL_IP` must be an address the host can actually bind, or Coturn will fail to start.

### Create the configuration

```bash
cp env.example .env
```

The `env.example` shipped in the release pins the matching image tag. The same file in the source repository is named [`.env.example`](../.env.example) with `latest` as the image; change it to a fixed release tag before use. All Compose commands below run inside the configuration directory.

Edit `.env` and replace every example address. On cloud hosts behind public NAT the public and NIC IPs usually differ — fill both; when the public IP is assigned directly to the NIC, they can be identical.

| Setting | Purpose / default |
| --- | --- |
| `STEERDESK_IMAGE` | Fixed release tag matching the deployment files |
| `EXTERNAL_IP` | Public IP used for the default TURN address and automatic certificate generation |
| `INTERNAL_IP` | NIC IP that Coturn listens and relays on |
| `STEERDESK_SERVER_PORT` | Shared WSS / HTTPS port, default `9099` in Compose |
| `COTURN_PORT` | STUN / TURN port, default `3478` |
| `MIN_PORT` / `MAX_PORT` | TURN media port range, default `50000`–`60000` |
| `COTURN_AUTH_SECRET` | Signature secret shared by signaling and Coturn; never given to clients |
| `COTURN_STATELESS_NONCE_SECRET` | Separate nonce secret; keep it stable once generated |
| `STEERDESK_DATA_DIR` | Data and certificate directory, default `/var/lib/steerdesk` |
| `STEERDESK_LOG_DIR` | Application log directory, default `/var/log/steerdesk` |

Run the command below twice and fill the two distinct outputs into the two secret fields:

```bash
openssl rand -hex 32
openssl rand -hex 32
```

Other common settings: `COTURN_PUBLIC_HOST` advertises a separate TURN domain / IP to clients (falls back to `EXTERNAL_IP`); `COTURN_CREDENTIAL_TTL_SECONDS` defaults to `3600` (range `60`–`86400`); `COTURN_LOG_LEVEL` defaults to `warning`; `COTURN_MEMORY_LIMIT` defaults to `512m`. The full list is documented in [`.env.example`](../.env.example).

Credential rules: the signaling server issues short-lived TURN credentials to native clients only; relaying for web sessions is requested by the controlled desktop. The shared secret lives only on the signaling server and Coturn.

### Ports and startup

Open the following in the firewall and cloud security groups:

| Port | Protocol | Purpose |
| --- | --- | --- |
| `STEERDESK_SERVER_PORT`, default `9099` | TCP | WSS, status endpoint, admin dashboard |
| `COTURN_PORT`, default `3478` | TCP / UDP | STUN / TURN |
| `MIN_PORT`–`MAX_PORT`, default `50000`–`60000` | UDP | TURN relay media |

```bash
sudo python3 install-linux.py compose
```

First start: `steerdesk_server` generates certificates and creates the database; `steerdesk_coturn` waits for the certificate files before starting. The Compose health check only verifies that the secrets and certificates exist — real verification is the status endpoint plus one actual client connection (below).

Port notes: examples in this guide use the Compose default **9099**; if you change `STEERDESK_SERVER_PORT`, update the example URLs and client configuration accordingly. A binary run directly without arguments listens on **9090**. The dashboard can also move to a [separate admin port](ADMIN_EN.md#separate-port), which binds loopback only by default and needs no public access.

### TURN relay destination restrictions

Relaying to these ranges is denied by default: the three private IPv4 ranges (`10.0.0.0/8`, `172.16.0.0/12`, `192.168.0.0/16`), link-local `169.254.0.0/16`, and the Alibaba Cloud metadata address `100.100.100.200`. LAN clients can still reach TURN and use public peers.

To relay to a specific internal device, append an entry to `services.coturn.command` in the deployment directory's `compose.yaml`, e.g. `--allowed-peer-ip=192.168.50.20` (replace with the real address and keep all five deny rules). A single-address allow rule overrides the deny rule of its range. Validate with `sudo docker compose config -q`, then apply with `sudo docker compose up -d --no-deps coturn`; recreating the container interrupts its in-flight relay sessions.

When the `--external-ip=EXTERNAL_IP/INTERNAL_IP` mapping is used, Coturn automatically allows the mapped `INTERNAL_IP`. If that address also carries SSH, web, or other services, restrict Coturn's traffic to it at the host firewall: only relay connections whose destination ports fall within `MIN_PORT`–`MAX_PORT` and their replies.

<a id="ice"></a>

## Custom ICE endpoints

By default the server derives STUN and UDP / TCP TURN endpoints from `COTURN_PUBLIC_HOST` (falling back to `EXTERNAL_IP`) and `COTURN_PORT`. To override them entirely, set `STEERDESK_ICE_SERVERS` — it **replaces** the default list rather than appending to it:

```dotenv
STEERDESK_ICE_SERVERS='[{"urls":["stun:203.0.113.10:3478"]},{"urls":["turn:203.0.113.10:3478?transport=udp","turn:203.0.113.10:3478?transport=tcp"]}]'
```

- Replace the example IPs with real addresses. TURN entries without `shared_secret` use `COTURN_AUTH_SECRET`; a per-entry secret must match the corresponding TURN server and stays server-side only.
- Unset or empty → default list; explicit `[]` → no STUN / TURN issued, local candidates only.
- The parser accepts `stun:` and `turn:` (UDP / TCP). STUN URLs reject a `transport` parameter, and the native ICE path does not support `turns:` yet. Limits: 16 entries, 32 URLs total, at most 8 distinct nodes each for STUN and TURN. Invalid configuration blocks startup; validation rules live in [the issuer implementation](../src/ice_server_config_issuer.cpp).
- Clients reporting `ice_config_version: 1` receive expiring session configurations instead. Native clients keep a legacy TURN credential compatibility path. Backup endpoints are configured here too. Changing `.env` requires recreating the signaling container; established media paths do not migrate to new addresses.

Web controllers (`web-*`) cannot claim TURN credentials at login or refresh; their session configuration contains STUN addresses only, and mixed groups keep the STUN entries. Controlled desktops still receive the full configuration. The browser must be able to reach the controlled peer's relay address and port over UDP, even when that peer relays over TURN/TCP.

## Certificates and client connections

<a id="clients"></a>

### Certificate files

Default location `${STEERDESK_DATA_DIR}/certs/`:

| File | Purpose |
| --- | --- |
| `steerdesk.hrids.com_root.crt` | Root certificate distributed to clients |
| `steerdesk.hrids.com_bundle.crt` | Server certificate chain |
| `steerdesk.hrids.com.key` | Server private key, stays on the server |

These three are **fixed file names**; the server does not need the actual `steerdesk.hrids.com` domain. The [generation script](../docker/generate_certs.sh) writes only `EXTERNAL_IP` into the certificate's IP list, so clients should connect via that IP. For a custom domain, provide a valid chain and key covering that domain, placed at the `bundle.crt` and `.key` paths. The [startup script](../docker/start.sh) reuses existing certificates: upgrading the image or changing the IP in `.env` keeps the old certificate. With a system-trusted CA, clients usually need no extra root import.

### Importing the root certificate on clients

Copy the deployment's `steerdesk.hrids.com_root.crt` to each client and import per platform:

```powershell
# Windows: admin PowerShell, substitute the real file path
certutil -addstore "Root" "C:\path\to\steerdesk.hrids.com_root.crt"
```

```bash
# Ubuntu / Debian
sudo cp /path/to/steerdesk.hrids.com_root.crt /usr/local/share/ca-certificates/
sudo update-ca-certificates
```

```bash
# macOS
sudo security add-trusted-cert -d -r trustRoot \
  -k /Library/Keychains/System.keychain /path/to/steerdesk.hrids.com_root.crt
```

iPhone / iPad: after manually installing the root-certificate profile, enable full trust under **Settings → General → About → Certificate Trust Settings**.

<a id="certificate-rotation"></a>

### Replacing legacy auto-generated certificates

Certificates issued by the old script last 3650 days, and iOS refuses connections even when the root is trusted. Check the server certificate dates with `openssl x509 -in steerdesk.hrids.com_bundle.crt -noout -dates`; the new script issues 825-day certificates — rotate before expiry.

1. On the server run `bash docker/generate_certs.sh <EXTERNAL_IP> <absolute path to a new empty directory>`. Each run produces a fresh set.
2. Distribute the new `steerdesk.hrids.com_root.crt` to all clients and enable trust; keep the old root trusted during the switch.
3. Run `sudo docker compose down`, move `${STEERDESK_DATA_DIR}/certs` aside, place the new directory at the original `certs` path, then `sudo docker compose up -d --no-build`.
4. Reconnect using the configured IP; remove the old root's trust once every client is confirmed. To roll back: stop the service, restore the backed-up certificate directory, start again.

### Configuring the controller and controlled peer

1. On the desktop client open **Settings → General → Self-Hosted Config**.
2. Enter the server IP / domain and signaling port `9090` (address without protocol, path, or port), then confirm. TURN endpoints are pushed by the server; no separate TURN port is needed.
3. Check **Self-Hosted Config** and click **Save** in the settings window. Both peers use the same configuration.
4. After trusting the certificate, reconnect the client, wait for the connection, and start a session with the ID and password shown on the controlled peer.

Notes: the desktop client uses the **system trust store**; this dialog has no certificate file picker. Re-check device IDs after switching servers. The current desktop enables SRTP automatically and interoperates with browsers.

- **Web:** set `window.STEERDESK_CONFIG.signalingUrl` before the main script loads — see the [web deployment guide](https://github.com/kunkundi/steerdesk-web-client/blob/HEAD/docs/DEPLOYMENT_EN.md#configuration). The browser must also trust the WSS certificate; session ICE endpoints come from the server.
- **Native mobile:** enter the same signaling host and port in the app's server settings. Certificate handling varies by platform; a system-trusted CA certificate is recommended, especially on Android. Platform details: [iOS](https://github.com/kunkundi/steerdesk/tree/HEAD/apps/ios) and [Android](https://github.com/kunkundi/steerdesk/tree/HEAD/apps/android) guides.

<a id="stats"></a>

## Status endpoint

`GET /stats` and `GET /api/stats` share the HTTPS port with WSS, require **no admin login**, return aggregate statistics, and allow cross-origin reads. The same port also serves the public `GET /api/version` (published client releases; see the [admin guide](ADMIN_EN.md#client-releases)):

```bash
curl --fail --cacert /var/lib/steerdesk/certs/steerdesk.hrids.com_root.crt \
  https://203.0.113.10:9099/stats
```

With a domain and trusted CA certificate this simplifies to `curl --fail https://your-domain.example.com:9099/stats`.

| Field | Meaning |
| --- | --- |
| `online_device_count` | Online native devices (desktop + mobile), excluding `web-*` and `C-*` |
| `online_pc_client_count` | Online desktop clients; native devices without a reported platform count here |
| `online_mobile_client_count` | Online iOS / Android clients identified by reported platform, excluding `web-*` and `C-*` |
| `online_web_client_count` | Online `web-*` clients |
| `online_cli_client_count` | Online `cli-*` controllers |
| `active_connection_count` | Active remote sessions, counted per host and per guest |
| `online_duration_seconds` | Sum of current-session online time across online devices |

Semantics: cumulative online / controlled / controlled-by totals are no longer tracked or returned; legacy columns remain in old databases but are unused, and new databases do not create them. Durations are in seconds. Device details are only available via `/api/admin/*` endpoints that require admin login.

<a id="build"></a>

## Building from source

The CI baseline is **Ubuntu 22.04, amd64 / arm64**. Prepare Git, a C++17 toolchain, and [Xmake](https://xmake.io/guide/quick-start.html) (third-party C++ dependencies are fetched by Xmake). The Linux package list matches CI:

```bash
sudo apt-get update
sudo apt-get install -y ca-certificates git curl unzip build-essential

git clone https://github.com/raynex-labs/steerdesk-server.git
cd steerdesk-server
xmake f -c -m release -y
xmake b -vy steerdesk_server
```

Confirm `xmake --version` works before the first build. Other platform options are in [xmake.lua](../xmake.lua); Windows x64 build and packaging are covered in [WINDOWS_EN.md](WINDOWS_EN.md). For debugging: `xmake f -m debug` to switch modes, `xmake r -d steerdesk_server` to run under a debugger.

### Regression and integration tests

The authentication-queue regression and legacy-protocol WSS integration test need Python 3, `websockets>=15`, and the `openssl` CLI:

```bash
xmake b credential_queue_test credential_server_fixture
xmake r credential_queue_test
# substitute the fixture path for your platform, architecture, and build mode
python3 tests/credential_server_integration.py \
  --fixture build/linux/x86_64/release/credential_server_fixture --clients 2100
```

The tests create an isolated certificate set and database in a temp directory and cover: source waits beyond 15 seconds, connection release on disconnect, queue expiry, concentrated login, login after stop, and login after restart. Every login performs a real Argon2id check and simulated clients never retry. TCP/TLS handshake concurrency is capped at 64 so the local listen queue does not overflow first. The concentrated-login case raises the loopback source quota, and a separate case covers source limits. Results do not imply the default configuration admits 2100 devices from one IP, nor production throughput.

### Packaging your own runtime image

The Dockerfile **only packages an already-compiled Linux binary**. Compile Release on Ubuntu 22.04 matching the target image architecture, then from the repository root:

```bash
# amd64; replace x86_64 with arm64 for arm64
install -Dm755 build/linux/x86_64/release/steerdesk_server dist/steerdesk_server
sudo docker build -f docker/dockerfile -t steerdesk-server:local .
```

Copy `.env.example` to `.env`, fill it per the Compose section, set `STEERDESK_IMAGE=steerdesk-server:local`, then:

```bash
sudo docker compose config -q
sudo docker compose pull coturn
sudo docker compose up -d --no-build
```

To run the binary without Compose, prepare `/var/lib/steerdesk/certs`, the database, and log paths as required by [main.cpp](../src/main.cpp). Note that `STEERDESK_DATA_DIR` / `STEERDESK_LOG_DIR` are Compose host-mount settings, not binary path arguments, and the binary does not generate certificates itself.

### CI test image

Successful builds of the default branch publish the multi-arch `registry.cn-hangzhou.aliyuncs.com/raynex-labs/steerdesk-server:test` image (the tag tracks later builds). Test environments can set `STEERDESK_IMAGE=registry.cn-hangzhou.aliyuncs.com/raynex-labs/steerdesk-server:test` in `.env` and follow the deployment section to pull and start; production should use a fixed release tag. Release artifacts and the image pipeline are described in the [CI workflow](../.github/workflows/build.yml).
