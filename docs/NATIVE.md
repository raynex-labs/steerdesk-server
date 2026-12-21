# Linux 原生部署（无 Docker）

[返回 README](../README.md) · [English](NATIVE_EN.md)

发布页提供 Linux amd64 / arm64 二进制（Windows x64 见 [WINDOWS.md](WINDOWS.md)），可在 Ubuntu 22.04 上以 systemd 直接运行信令服务。**完成前三节即可连接客户端**；两端无法直连时再按第 4 节装 Coturn，已有域名和 HTTPS 入口可参考第 5 节的 Nginx 配置。老系统报缺 `GLIBC_*` / `GLIBCXX_*` 时，换兼容主机或按[源码构建](DEPLOYMENT.md#build)在目标系统编译。

## 第 1 步：下载同一版本的程序与页面文件

全新安装先 `sudo -i`，后续命令都在同一个 root Bash 会话里执行。在发布页选带 `install-linux.py` 的 Linux ZIP 版本，脚本会把 `TAG` 设为该发布标签：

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

## 第 2 步：创建服务账户并放置证书

程序使用固定的证书、数据库、日志路径；`STEERDESK_DATA_DIR` / `STEERDESK_LOG_DIR` 只对 Compose 挂载有意义。服务账户需要读证书和私钥、写数据库和日志目录：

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

证书二选一，已有部署保留原证书和私钥：

**按 IP 连接** —— 把示例 IP 换成客户端实际访问的服务器 IP。脚本在临时目录生成新证书并装入服务目录；`steerdesk.hrids.com_root.crt` 分发到两端，按[客户端证书说明](DEPLOYMENT.md#clients)导入信任库，私钥留在服务器：

```bash
PUBLIC_IP=203.0.113.10
bash "$WORK/generate_certs.sh" "$PUBLIC_IP" "$WORK/certs"
install -o root -g steerdesk -m 0640 "$WORK/certs/steerdesk.hrids.com.key" "$CERT_DIR/"
install -m 0644 "$WORK/certs/"*.crt "$CERT_DIR/"
```

**按域名连接** —— 使用已签发且覆盖该域名的证书，下面以 `desk.example.com` 的 Let's Encrypt 证书为例（换成实际路径）。续期后记得更新这两份副本：

```bash
install -m 0644 /etc/letsencrypt/live/desk.example.com/fullchain.pem "$CERT_DIR/steerdesk.hrids.com_bundle.crt"
install -o root -g steerdesk -m 0640 /etc/letsencrypt/live/desk.example.com/privkey.pem "$CERT_DIR/steerdesk.hrids.com.key"
```

## 第 3 步：启动服务、验证并连接客户端

需要管理后台时，先编辑 `/etc/steerdesk/server.env`（每行一条 `变量名=值`）加入 `ADMIN_USERNAME` 与 `ADMIN_PASSWORD`；留空则后台关闭。systemd 从该文件读配置。想启用[独立管理端口](ADMIN.md#separate-port)可加 `STEERDESK_ADMIN_PORT=9100`。监听端口由命令行参数传入，这里用默认 `9090`：

```bash
python3 "$WORK/install-linux.py" systemd --port 9090
systemctl is-active steerdesk-server
```

预期输出 `active`。首次启动监听可能稍晚就绪，下面的检查会自动重试。IP 证书场景通过回环地址访问本机服务、按证书内实际 IP 验证 TLS；成功时 `/stats` 返回含 `online_device_count` 的 JSON：

```bash
curl --fail --retry 5 --retry-connrefused --cacert "$CERT_DIR/steerdesk.hrids.com_root.crt" \
  --connect-to "$PUBLIC_IP:9090:127.0.0.1:9090" "https://$PUBLIC_IP:9090/stats"
```

受信任域名证书改用：`curl --fail --retry 5 --retry-connrefused --resolve desk.example.com:9090:127.0.0.1 https://desk.example.com:9090/stats`。直接对外提供信令时，在防火墙与云安全组放行 **TCP 9090**，再从外部网络访问同一地址（去掉本机测试用的 `--connect-to` / `--resolve`）。

客户端配置：控制端与被控端都在 **设置 → 常规 → 自建服务配置** 填主机名 / IP 与端口 `9090`，启用并保存。后台入口 `https://你的主机:9090/admin`。只做到这一步的服务没有配置 STUN / TURN，能否远控取决于两端能否直连。

<a id="turn"></a>

## 第 4 步：需要中继时安装 Coturn

示例在同一台全新服务器上装 Ubuntu 的 Coturn，使用 SteerDesk 客户端支持的 `turn:` UDP / TCP。已有 TURN 服务时更简单：在 `/etc/steerdesk/server.env` 设 `COTURN_PUBLIC_HOST`、`COTURN_PORT` 和与该服务一致的 `COTURN_AUTH_SECRET`，重启 `steerdesk-server` 即可；多节点见 [ICE 配置](DEPLOYMENT.md#ice)。

先用 `ip -br -4 address` 看网卡地址，`PUBLIC_IP` 填客户端可达的公网 IPv4，`LOCAL_IP` 填 Coturn 可绑定的网卡 IPv4（公网 IP 直接在网卡上时两者相同）。下面的初始化只跑一次：生成共享密钥并替换软件包默认配置；升级时保留已配置的密钥。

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

防火墙、云安全组、公网 NAT 放行或映射 Coturn 的 **3478/TCP 与 UDP**、**50000–60000/UDP**；NAT 要保留每个中继端口的端口号。验证：从两个不同网络建立远控会话；用 Web 控制端时在浏览器 WebRTC 诊断页看所选 ICE 候选对，类型为 `relay` 才说明流量走了 TURN；选中直连候选时换无法直连的网络组合复测。

<a id="nginx"></a>

## 第 5 步：经 Nginx 使用域名与 443（可选）

信令域名解析到 Nginx，并先完成第 2 步的**域名证书**。此例假定 Nginx 与 SteerDesk 同机、后端证书覆盖该域名：安装 Nginx（`apt-get install -y nginx`），配置存为 `/etc/nginx/conf.d/steerdesk.conf`，全部 `desk.example.com` 换成自己的域名；后端用私有 CA 域名证书时，`proxy_ssl_trusted_certificate` 指向该 CA 的 PEM：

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

客户端两端填该域名与端口 **443**。防火墙可把 9090 收缩为本机访问、对外只开 443/TCP。代理转发 WSS 与 HTTPS，TURN 中继仍走第 4 步端口。限流按 TCP 对端地址计算，经反代的客户端共享代理地址的额度。

## 日常运维

- **排错**：启动失败看 `systemctl status steerdesk-server`、`journalctl -u steerdesk-server -n 50`、`/var/log/steerdesk/steerdesk-server_YYYY-MM-DD.log`；中继问题看 `journalctl -u coturn -n 50`；改过环境文件后 `systemctl restart steerdesk-server`。
- **升级**：先停 `steerdesk-server`，备份 `/var/lib/steerdesk/`（证书与整个数据库目录）、`/etc/steerdesk/`、Coturn 配置、旧二进制与后台静态文件；按第 1 步换成同一新 tag 的程序与静态文件，启动后复验 `/stats` 和一次客户端连接。回滚用原版本加升级前备份。

**本地验证范围。** v1.0.0 的 arm64 发布包在全新 Ubuntu 22.04 虚拟机上以 systemd 服务运行；amd64 发布包通过 QEMU 用户态模拟与 Ubuntu 22.04 amd64 运行库验证。两种架构均通过 HTTPS 状态检查、Nginx WSS 登录和后台登录测试。在模拟公网 NAT 环境中，外侧客户端使用服务端签发的临时凭据，分别经 UDP 和 TCP 接入 Coturn 并成功收发中继数据。
