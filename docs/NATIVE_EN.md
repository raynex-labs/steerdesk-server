# Native Linux Deployment (No Docker)

[Back to README](../README.md) · [中文](NATIVE.md)

The Releases page provides Linux amd64 / arm64 binaries (Windows x64: [WINDOWS_EN.md](WINDOWS_EN.md)) that run the signaling service under systemd on Ubuntu 22.04. **The first three sections are enough to connect clients**; install Coturn from section 4 only when the peers cannot connect directly, and see section 5 for Nginx if you already have a domain and HTTPS entry. If an older system reports missing `GLIBC_*` / `GLIBCXX_*`, switch to a compatible host or build from source on the target system per [the build guide](DEPLOYMENT_EN.md#build).

## Step 1: Download matching binaries and web files

For a fresh install run `sudo -i` first and keep all later commands in that same root Bash session. On the Releases page pick a Linux ZIP version that bundles `install-linux.py`; the script sets `TAG` to that release tag:

```bash
set -e
apt-get update
apt-get install -y ca-certificates curl unzip python3 openssl libsqlite3-0 libstdc++6
read -rp 'Release tag (vX.Y.Z): ' TAG
ARCH=$(dpkg --print-architecture)
case "$ARCH" in amd64|arm64) ;; *) echo "Unsupported architecture: $ARCH"; exit 1 ;; esac
WORK=$(mktemp -d)
cd "$WORK"
curl -fL --retry 3 -o server.zip \
  "https://github.com/raynex-labs/steerdesk-server/releases/download/$TAG/steerdesk_server-linux-$ARCH.zip"
unzip -q server.zip
```

## Step 2: Create the service account and place certificates

The program uses fixed certificate, database, and log paths; `STEERDESK_DATA_DIR` / `STEERDESK_LOG_DIR` only matter for Compose mounts. The service account must read certificates and the private key and write to the database and log directories:

```bash
getent passwd steerdesk >/dev/null || useradd --system --user-group \
  --home-dir /var/lib/steerdesk --no-create-home --shell /usr/sbin/nologin steerdesk
install -d -m 0755 /var/lib/steerdesk
CERT_DIR=/var/lib/steerdesk/certs
install -d -o root -g steerdesk -m 0750 "$CERT_DIR"
install -d -o steerdesk -g steerdesk -m 0750 /var/lib/steerdesk/db /var/log/steerdesk
install -d -m 0700 /etc/steerdesk
touch /etc/steerdesk/server.env
chmod 0600 /etc/steerdesk/server.env
```

Pick one certificate option; existing deployments keep their certificates and key:

**Connect by IP** — replace the example IP with the address clients actually reach. The script generates fresh certificates into a temp directory and installs them; distribute `steerdesk.hrids.com_root.crt` to both peers and import per the [client certificate guide](DEPLOYMENT_EN.md#clients). The private key stays on the server:

```bash
PUBLIC_IP=203.0.113.10
bash "$WORK/generate_certs.sh" "$PUBLIC_IP" "$WORK/certs"
install -o root -g steerdesk -m 0640 "$WORK/certs/steerdesk.hrids.com.key" "$CERT_DIR/"
install -m 0644 "$WORK/certs/"*.crt "$CERT_DIR/"
```

**Connect by domain** — use an issued certificate covering the domain; the example uses Let's Encrypt certificates for `desk.example.com` (substitute real paths). Update both copies after renewal:

```bash
install -m 0644 /etc/letsencrypt/live/desk.example.com/fullchain.pem "$CERT_DIR/steerdesk.hrids.com_bundle.crt"
install -o root -g steerdesk -m 0640 /etc/letsencrypt/live/desk.example.com/privkey.pem "$CERT_DIR/steerdesk.hrids.com.key"
```

## Step 3: Start the service, verify, connect clients

For the admin dashboard, add `ADMIN_USERNAME` and `ADMIN_PASSWORD` to `/etc/steerdesk/server.env` first (one `VARIABLE=value` per line, your own passwords); leaving them empty disables the dashboard. systemd reads that file. To enable a [separate admin port](ADMIN_EN.md#separate-port), also set `STEERDESK_ADMIN_PORT=9100`. The listen port comes from the command line; the example uses the default `9090`:

```bash
python3 "$WORK/install-linux.py" systemd --port 9090
systemctl is-active steerdesk-server
```

Expected output: `active`. The listener may come up slightly late on first start; the check below retries. With an IP certificate this reaches the local service via loopback while verifying TLS against the IP in the certificate; on success `/stats` returns JSON containing `online_device_count`:

```bash
curl --fail --retry 5 --retry-connrefused --cacert "$CERT_DIR/steerdesk.hrids.com_root.crt" \
  --connect-to "$PUBLIC_IP:9090:127.0.0.1:9090" "https://$PUBLIC_IP:9090/stats"
```

With a trusted domain certificate use: `curl --fail --retry 5 --retry-connrefused --resolve desk.example.com:9090:127.0.0.1 https://desk.example.com:9090/stats`. To serve signaling directly, open **TCP 9090** in the firewall and cloud security groups, then hit the same address from an external network (dropping the local-test `--connect-to` / `--resolve`).

Client setup: on both controller and controlled peer open **Settings → General → Self-Hosted Config**, enter the hostname / IP and port `9090`, enable, and save. Dashboard: `https://your-host:9090/admin`. A setup stopped here has no STUN / TURN configured — remote sessions depend on direct connectivity.

<a id="turn"></a>

## Step 4: Install Coturn when a relay is needed

The example installs Ubuntu's Coturn on the same fresh server using `turn:` UDP / TCP, which SteerDesk clients support. With an existing TURN server, simply set `COTURN_PUBLIC_HOST`, `COTURN_PORT`, and that server's `COTURN_AUTH_SECRET` in `/etc/steerdesk/server.env` and restart `steerdesk-server`; multiple nodes are covered by [ICE configuration](DEPLOYMENT_EN.md#ice).

Check NIC addresses with `ip -br -4 address`. Set `PUBLIC_IP` to the public IPv4 clients can reach and `LOCAL_IP` to a NIC IPv4 Coturn can bind (identical when the public IP sits directly on the NIC). The initialization below runs once: it generates the shared secret and replaces the package defaults. Keep configured secrets across upgrades.

```bash
apt-get install -y coturn
PUBLIC_IP=203.0.113.10
LOCAL_IP=192.168.1.10
TURN_SECRET=$(openssl rand -hex 32)
cat >>/etc/steerdesk/server.env <<EOF
COTURN_PUBLIC_HOST=$PUBLIC_IP
COTURN_PORT=3478
COTURN_AUTH_SECRET=$TURN_SECRET
EOF
cp -p /etc/turnserver.conf /etc/steerdesk/turnserver.conf.original
install -o root -g turnserver -m 0640 /dev/null /etc/turnserver.conf
cat >/etc/turnserver.conf <<EOF
listening-ip=$LOCAL_IP
relay-ip=$LOCAL_IP
external-ip=$PUBLIC_IP/$LOCAL_IP
listening-port=3478
min-port=50000
max-port=60000
realm=steerdesk
fingerprint
use-auth-secret
static-auth-secret=$TURN_SECRET
no-tls
no-dtls
no-cli
no-multicast-peers
denied-peer-ip=10.0.0.0-10.255.255.255
denied-peer-ip=172.16.0.0-172.31.255.255
denied-peer-ip=192.168.0.0-192.168.255.255
denied-peer-ip=169.254.0.0-169.254.255.255
denied-peer-ip=100.100.100.200
syslog
EOF
unset TURN_SECRET
systemctl enable coturn
systemctl restart coturn steerdesk-server
systemctl is-active coturn steerdesk-server
```

Open or map Coturn's **3478/TCP and UDP** and **50000–60000/UDP** in the firewall, cloud security groups, and any public NAT; NAT must preserve each relay port number. Verification: establish a remote session from two different networks; with a web controller, check the selected ICE candidate pair on the browser's WebRTC diagnostics page — a `relay` type means traffic goes through TURN. If a direct candidate wins, retest across network combinations that cannot connect directly.

<a id="nginx"></a>

## Step 5: Domain and port 443 via Nginx (optional)

Point the signaling domain at Nginx and complete the **domain certificate** setup from step 2 first. The example assumes Nginx and SteerDesk share a host and the backend certificate covers the domain: install Nginx (`apt-get install -y nginx`), save this as `/etc/nginx/conf.d/steerdesk.conf`, replace every `desk.example.com`, and point `proxy_ssl_trusted_certificate` at the CA's PEM when the backend uses a private-CA domain certificate:

```nginx
map $http_upgrade $steerdesk_connection {
    default upgrade;
    ''      close;
}

server {
    listen 443 ssl;
    server_name desk.example.com;
    ssl_certificate     /etc/letsencrypt/live/desk.example.com/fullchain.pem;
    ssl_certificate_key /etc/letsencrypt/live/desk.example.com/privkey.pem;

    location / {
        proxy_pass https://127.0.0.1:9090;
        proxy_ssl_server_name on;
        proxy_ssl_name desk.example.com;
        proxy_ssl_trusted_certificate /etc/ssl/certs/ca-certificates.crt;
        proxy_ssl_verify on;
        proxy_ssl_verify_depth 3;

        proxy_http_version 1.1;
        proxy_set_header Host $host;
        proxy_set_header Upgrade $http_upgrade;
        proxy_set_header Connection $steerdesk_connection;
        proxy_read_timeout 1h;
    }
}
```

```bash
nginx -t && systemctl reload nginx
curl --fail --retry 5 --retry-connrefused https://desk.example.com/stats
```

Clients on both ends enter the domain and port **443**. In the firewall you can restrict 9090 to localhost and expose only 443/TCP. The proxy forwards WSS and HTTPS; TURN relaying still uses the ports from step 4. Rate limiting keys on the TCP peer address, so clients behind the proxy share the proxy's quota.

## Day-to-day operations

- **Troubleshooting**: for startup failures check `systemctl status steerdesk-server`, `journalctl -u steerdesk-server -n 50`, and `/var/log/steerdesk/steerdesk-server_YYYY-MM-DD.log`; relay issues: `journalctl -u coturn -n 50`. After editing the environment file run `systemctl restart steerdesk-server`.
- **Upgrades**: stop `steerdesk-server`, back up `/var/lib/steerdesk/` (certificates and the whole database directory), `/etc/steerdesk/`, the Coturn configuration, the old binary, and the dashboard static files. Swap in the same new tag's binaries and static files per step 1, start, and re-verify `/stats` plus one client connection. Rollback uses the original version and pre-upgrade backups.

**Local verification.** The v1.0.0 arm64 release ran as a systemd service on a fresh Ubuntu 22.04 VM; the amd64 release ran under QEMU user-mode emulation with Ubuntu 22.04 amd64 libraries. Both passed HTTPS stats, Nginx WSS login, and admin login checks. From outside a simulated public NAT, a client used server-issued credentials to exchange relayed data through Coturn over both UDP and TCP.
