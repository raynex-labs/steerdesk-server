# SteerDesk Server

The self-hosted server for SteerDesk. One process delivers every core service: WSS signaling, device registration and password verification, presence tracking, session coordination, and short-lived TURN credential issuance — with a web admin dashboard included.

Current version: **v1.0.0**

[中文](README.md) · [Docs](docs/) · [Report an issue](https://github.com/raynex-labs/steerdesk-server/issues) · [LICENSE](LICENSE)

## What it does

- **Signaling** — device login, session setup, and message relay over WSS
- **Device management** — device identities, password verification, presence, and session records, all persisted in SQLite
- **Relay support** — issues short-lived TURN credentials on demand; clients prefer direct P2P and fall back to Coturn relay when needed
- **Admin dashboard** — served at `/admin`: online and daily-active metrics, session management, device-data export and cleanup, client release publishing

Companion projects: [SteerDesk desktop client](https://github.com/kunkundi/steerdesk) · [SteerDesk web client](https://github.com/kunkundi/steerdesk-web-client) · [Coturn](https://github.com/coturn/coturn) (relay service, bundled automatically in Compose deployments)

## Quick start (Docker Compose)

Requirements: a Linux host with a public IP (amd64 / arm64), Docker Engine, and the Compose plugin.

**1. Create a deployment directory and generate two secrets**

```sh
mkdir steerdesk && cd steerdesk
cp env.example .env
openssl rand -hex 32   # for COTURN_AUTH_SECRET
openssl rand -hex 32   # for COTURN_STATELESS_NONCE_SECRET
```

**2. Edit `.env` and confirm at least these settings**

| Setting | Notes |
| --- | --- |
| `EXTERNAL_IP` / `INTERNAL_IP` | Public IP reachable by clients; local IP Coturn binds to |
| `COTURN_AUTH_SECRET` / `COTURN_STATELESS_NONCE_SECRET` | The two distinct secrets generated above |
| `ADMIN_USERNAME` / `ADMIN_PASSWORD` | Admin dashboard credentials; leave empty to disable the dashboard |
| `STEERDESK_IMAGE` | Server image tag; adjust to the image you actually use |

The full variable list is documented in [.env.example](.env.example).

**3. Open the ports** (both the host firewall and cloud security groups)

| Port | Protocol | Purpose |
| --- | --- | --- |
| `9099` | TCP | WSS signaling, HTTPS stats and version endpoint, and admin dashboard |
| `3478` | TCP / UDP | STUN / TURN |
| `50000`–`60000` | UDP | TURN relay range |

**4. Start**

```sh
sudo python3 install-linux.py compose
# or manually:
sudo docker compose config -q && sudo docker compose pull && sudo docker compose up -d
```

**5. Verify**

```sh
sudo docker compose ps
curl --fail --cacert /var/lib/steerdesk/certs/steerdesk.hrids.com_root.crt \
  https://<server-ip>:9099/stats
```

The first start creates the database and generates a self-signed certificate for `EXTERNAL_IP` when none exists. `/stats` requires no login and returns aggregate metrics.

## Other deployment options

| Method | Default signaling port | Guide |
| --- | --- | --- |
| Native Linux (systemd) | 9090/TCP | [NATIVE_EN.md](docs/NATIVE_EN.md) |
| Native Windows (x64) | 9090/TCP | [WINDOWS_EN.md](docs/WINDOWS_EN.md) |
| Docker Compose (above) | 9099/TCP | [DEPLOYMENT_EN.md](docs/DEPLOYMENT_EN.md) |

All documentation: [Deployment](docs/DEPLOYMENT_EN.md) · [Admin dashboard](docs/ADMIN_EN.md) · [Operations](docs/OPERATIONS_EN.md) · [Native Linux](docs/NATIVE_EN.md) · [Windows](docs/WINDOWS_EN.md)

## Client setup

1. Trust the server certificate: import `${STEERDESK_DATA_DIR}/certs/steerdesk.hrids.com_root.crt` from your deployment into each client's trust store; use a proper certificate chain when serving a domain
2. Desktop client: **Settings → General → Self-Hosted Config**, enter the host and signaling port, enable, and save; both peers must point at the same server
3. TURN endpoints are pushed by the server — clients need no relay configuration

Certificate details and per-platform trust commands: [DEPLOYMENT_EN.md](docs/DEPLOYMENT_EN.md#clients).

## Admin dashboard

With `ADMIN_USERNAME` / `ADMIN_PASSWORD` set, open `https://server:9099/admin`. Available pages cover the runtime overview, server resources, data management, risk controls, announcements, client releases, and settings; the dashboard can also listen on its own port (`STEERDESK_ADMIN_PORT`). See [ADMIN_EN.md](docs/ADMIN_EN.md) for features and metric definitions.

## Operations notes

- Data and logs default to `/var/lib/steerdesk` and `/var/log/steerdesk`; on Windows they live under `db` and `logs` inside the installation directory
- Back up `.env`, `compose.yaml`, certificates, and the database before upgrading; password digests are upgraded after successful verification and older servers cannot read the new format, so rollback requires a pre-upgrade backup
- Default retention: 185 days for logs, offline devices cleaned after 180 days; signaling connection cap is 8,192 — these are configuration defaults, not throughput guarantees

More details in [OPERATIONS_EN.md](docs/OPERATIONS_EN.md).

## Building from source

Requirements: Git, a C++17 compiler, and [Xmake](https://xmake.io). Baseline environment: Ubuntu 22.04 (amd64 / arm64).

```sh
xmake f -m release
xmake
```

Regression tests run per target, e.g. `xmake run presence_manager_test`, `xmake run device_retention_test`, `xmake run turn_credentials_test` (see [tests/](tests/) and [DEPLOYMENT_EN.md#build](docs/DEPLOYMENT_EN.md#build) for the full list).

Dependency setup, test instructions, and image packaging: [DEPLOYMENT_EN.md#build](docs/DEPLOYMENT_EN.md#build).

## License

[LGPL-3.0](LICENSE)
