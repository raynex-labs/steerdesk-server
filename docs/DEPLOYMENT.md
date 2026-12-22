# 部署指南

[返回项目首页](../README.md) · [English](DEPLOYMENT_EN.md)

本文覆盖 Docker Compose 部署的完整流程、证书与客户端接入、公开状态接口，以及源码构建与镜像打包。Linux 无 Docker 的 systemd 部署见 [NATIVE.md](NATIVE.md)，Windows x64 见 [WINDOWS.md](WINDOWS.md)。

**目录**：[Compose 部署](#compose) · [自定义 ICE 节点](#ice) · [证书与客户端](#clients) · [状态接口](#stats) · [源码构建](#build)

<a id="compose"></a>

## Compose 部署

### 准备工作

- Linux amd64 / arm64 宿主机，装有 Docker Engine 与 Compose 插件，`docker compose version` 可以执行；使用安装器还需要 systemd 与 Python 3.8+。
- 从[发布页](https://github.com/raynex-labs/steerdesk-server/releases)下载 `steerdesk-compose.zip`，解压到只允许受信任宿主机管理员写入的部署目录。
- Compose 使用主机网络。`INTERNAL_IP` 必须是宿主机真实可绑定的地址，否则 Coturn 启动失败。

### 生成配置

```bash
cp env.example .env
```

Release 附带的 `env.example` 已固定对应镜像 tag。源码仓库中的同名文件叫 [`.env.example`](../.env.example)，镜像值为 `latest`，复制使用前请改为目标发布 tag。本节之后的 Compose 命令都在该配置目录执行。

编辑 `.env`，替换全部示例地址。云主机经公网 NAT 出网时公网 IP 与网卡 IP 通常不同，两项各填各的；公网 IP 直接配在网卡上时两项相同。

| 配置 | 用途 / 默认值 |
| --- | --- |
| `STEERDESK_IMAGE` | 与部署文件配套的固定发布 tag |
| `EXTERNAL_IP` | 公网 IP，默认 TURN 地址与自动证书生成均使用它 |
| `INTERNAL_IP` | Coturn 监听和中继的本机网卡 IP |
| `STEERDESK_SERVER_PORT` | WSS / HTTPS 共用端口，Compose 默认 `9099` |
| `COTURN_PORT` | STUN / TURN 端口，默认 `3478` |
| `MIN_PORT` / `MAX_PORT` | TURN 媒体端口范围，默认 `50000`–`60000` |
| `COTURN_AUTH_SECRET` | 信令服务与 Coturn 共享的签名密钥，不下发给客户端 |
| `COTURN_STATELESS_NONCE_SECRET` | 独立 nonce 密钥，生成后持久保存 |
| `STEERDESK_DATA_DIR` | 数据与证书目录，默认 `/var/lib/steerdesk` |
| `STEERDESK_LOG_DIR` | 业务日志目录，默认 `/var/log/steerdesk` |

两个密钥各运行一次下面的命令，用两个不同的输出分别填写：

```bash
openssl rand -hex 32
openssl rand -hex 32
```

其他常用项：`COTURN_PUBLIC_HOST` 向客户端公布独立的 TURN 域名 / IP（留空用 `EXTERNAL_IP`）；`COTURN_CREDENTIAL_TTL_SECONDS` 凭据有效期，默认 `3600`，范围 `60`–`86400`；`COTURN_LOG_LEVEL` 默认 `warning`；`COTURN_MEMORY_LIMIT` 默认 `512m`。全部参数见 [环境变量示例](../.env.example)。

凭据签发规则：信令服务只为原生客户端签发临时 TURN 凭据；Web 会话的中继由被控桌面端申请。共享密钥只存在于信令服务与 Coturn 两侧。

### 端口与启动

防火墙与云安全组放通：

| 端口 | 协议 | 用途 |
| --- | --- | --- |
| `STEERDESK_SERVER_PORT`，默认 `9099` | TCP | WSS、状态接口、版本接口与管理后台 |
| `COTURN_PORT`，默认 `3478` | TCP / UDP | STUN / TURN |
| `MIN_PORT`–`MAX_PORT`，默认 `50000`–`60000` | UDP | TURN 中继媒体 |

```bash
sudo python3 install-linux.py compose
```

首次启动：`steerdesk_server` 生成证书并建库；`steerdesk_coturn` 等证书文件就绪后启动。Compose 健康检查只确认密钥和证书文件存在，真正的验证要靠状态接口和一次实际客户端连接（见下文）。

端口说明：本文连接示例统一用 Compose 默认端口 **9099**；改了 `STEERDESK_SERVER_PORT` 后，示例 URL 和客户端配置同步替换。直接运行二进制且不带参数时默认端口是 **9090**。后台可改用[独立管理端口](ADMIN.md#separate-port)，默认仅监听回环地址，无需对公网放行。

### TURN 中继目的地址限制

默认拒绝向以下网段转发中继流量：三个 IPv4 私网段（`10.0.0.0/8`、`172.16.0.0/12`、`192.168.0.0/16`）、链路本地 `169.254.0.0/16`、阿里云实例元数据 `100.100.100.200`。局域网客户端仍可连 TURN 并访问公网对端。

确需经 TURN 访问某台内网设备时，在部署目录的 `compose.yaml` 中给 `services.coturn.command` 追加一条，如 `--allowed-peer-ip=192.168.50.20`（替换为真实地址，五条拒绝规则保留）。单地址允许规则优先于所在网段的拒绝规则。执行 `sudo docker compose config -q` 校验后用 `sudo docker compose up -d --no-deps coturn` 应用；重建容器会中断该实例上正在进行的中继会话。

若使用 `--external-ip=EXTERNAL_IP/INTERNAL_IP` 映射，映射中的 `INTERNAL_IP` 会被自动放行。该地址若同时承载 SSH、Web 等服务，可在宿主机防火墙上把 Coturn 发往该地址的流量限制为：目的端口位于 `MIN_PORT`–`MAX_PORT` 的中继连接及其回包。

<a id="ice"></a>

## 自定义 ICE 节点

默认按 `COTURN_PUBLIC_HOST`（空则 `EXTERNAL_IP`）与 `COTURN_PORT` 生成 STUN、UDP / TCP TURN 节点并下发给客户端。需要完全自定义时设置 `STEERDESK_ICE_SERVERS` —— 它**整体替换**默认列表，不是追加：

```dotenv
STEERDESK_ICE_SERVERS='[{"urls":["stun:203.0.113.10:3478"]},{"urls":["turn:203.0.113.10:3478?transport=udp","turn:203.0.113.10:3478?transport=tcp"]}]'
```

- 示例 IP 换成实际地址；TURN 条目省略 `shared_secret` 时使用 `COTURN_AUTH_SECRET`，单独指定的密钥必须与对应 TURN 服务一致且只存服务端。
- 变量未设置或留空 → 默认列表；显式 `[]` → 不下发 STUN / TURN，仅本地候选。
- 解析器支持 `stun:` 与 `turn:`（UDP / TCP）；STUN URL 不接受 `transport` 参数，原生 ICE 路径暂不支持 `turns:`。上限：16 个条目、合计 32 个 URL，STUN / TURN 各最多 8 个不同节点。非法配置会阻止服务启动，校验逻辑见 [配置签发实现](../src/ice_server_config_issuer.cpp)。
- 上报 `ice_config_version: 1` 的客户端改收带有效期的会话配置；原生端保留旧版 TURN 凭据兼容路径。备用节点也在此配置。修改 `.env` 后需重建信令容器；已建立的媒体路径不随地址修改迁移。

Web 控制端（`web-*`）在登录和刷新时都领不到 TURN 凭据，其会话配置只含 STUN 地址；混合组保留其中的 STUN 项。被控桌面端仍收完整配置。浏览器需要能用 UDP 访问被控端的中继地址与端口，即使被控端走 TURN/TCP。

## 证书与客户端连接

<a id="clients"></a>

### 证书文件

默认位于 `${STEERDESK_DATA_DIR}/certs/`：

| 文件 | 用途 |
| --- | --- |
| `steerdesk.hrids.com_root.crt` | 分发给客户端的根证书 |
| `steerdesk.hrids.com_bundle.crt` | 服务端证书链 |
| `steerdesk.hrids.com.key` | 服务端私钥，留在服务器 |

这三种是**固定文件名**，不要求服务器真的使用 `steerdesk.hrids.com` 域名。[自动生成脚本](../docker/generate_certs.sh)只把 `EXTERNAL_IP` 写进证书 IP 列表，客户端请用该 IP 连接。使用自定义域名时，提供包含该域名的有效证书链与私钥，分别放到 `bundle.crt`、`.key` 对应路径。[启动脚本](../docker/start.sh)会复用已有证书：升级镜像或修改 `.env` 里的 IP 都不会更换原证书。用系统信任的 CA 签发证书时，客户端一般无需额外导入根证书。

### 在客户端导入根证书

把部署的 `steerdesk.hrids.com_root.crt` 复制到客户端后按平台导入：

```powershell
# Windows：管理员 PowerShell，替换为实际文件路径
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

iPhone / iPad：手动安装根证书描述文件后，到 **设置 → 通用 → 关于本机 → 证书信任设置** 为该根证书开启完全信任。

<a id="certificate-rotation"></a>

### 更换旧版自动生成的证书

旧脚本签发的服务器证书有效期 3650 天，iOS 会拒绝连接（即使根证书已信任）。用 `openssl x509 -in steerdesk.hrids.com_bundle.crt -noout -dates` 查看有效期；新脚本签发的是 825 天，到期前应换证。

1. 服务器上运行 `bash docker/generate_certs.sh <EXTERNAL_IP> <新建空目录的绝对路径>`，脚本每次生成一整套新证书。
2. 新目录中的 `steerdesk.hrids.com_root.crt` 分发到所有客户端并启用信任；切换期间保留旧根证书信任。
3. `sudo docker compose down` 后，把 `${STEERDESK_DATA_DIR}/certs` 移去备份，新目录放回原 `certs` 路径，再 `sudo docker compose up -d --no-build`。
4. 按配置 IP 重新连接，确认全部正常后移除旧根证书信任。回退方式：停服务、还原备份的证书目录、再启动。

### 配置控制端与被控端

1. 桌面端打开 **设置 → 常规 → 自建服务配置**。
2. 填服务器 IP / 域名与信令端口 `9099`（地址不含协议、路径、端口），确认后返回。TURN 地址由服务端下发，无需单独填。
3. 勾选 **自建服务配置**，点设置窗口的 **保存**。两端使用同一套服务配置。
4. 证书信任后重连客户端，等连接成功，用被控端显示的 ID 与密码发起连接。

补充说明：桌面端走**系统信任库**，该配置窗口没有证书文件选择器；切换服务器后重新核对设备 ID；当前桌面端自动启用 SRTP，可与浏览器互通。

- **Web：** 在主脚本加载前设置 `window.STEERDESK_CONFIG.signalingUrl`，详见 [Web 部署指南](https://github.com/kunkundi/steerdesk-web-client/blob/HEAD/docs/DEPLOYMENT.md#configuration)。浏览器同样要信任 WSS 证书；会话 ICE 节点由服务端下发。
- **原生移动端：** 在应用服务器设置里填同一信令主机与端口。证书处理因平台而异，建议用系统受信 CA 签发的证书（Android 尤其如此）；平台细节见 [iOS](https://github.com/kunkundi/steerdesk/tree/HEAD/apps/ios) 与 [Android](https://github.com/kunkundi/steerdesk/tree/HEAD/apps/android) 应用说明。

<a id="stats"></a>

## 状态接口

`GET /stats`、`GET /api/stats` 与 WSS 共用 HTTPS 端口，**无需管理登录**，返回汇总统计并允许跨域；同一端口还提供无需登录的 `GET /api/version`（已发布的客户端版本，见[后台管理指南](ADMIN.md#client-releases)）：

```bash
curl --fail --cacert /var/lib/steerdesk/certs/steerdesk.hrids.com_root.crt \
  https://203.0.113.10:9099/stats
```

域名 + 受信 CA 证书时可简化为 `curl --fail https://your-domain.example.com:9099/stats`。

| 字段 | 含义 |
| --- | --- |
| `online_device_count` | 在线原生设备总数（电脑 + 移动端），排除 `web-*` 与 `C-*` |
| `online_pc_client_count` | 在线电脑客户端数，未上报平台的原生设备计入此项 |
| `online_mobile_client_count` | 在线 iOS / Android 客户端数，按上报平台识别，排除 `web-*` 与 `C-*` |
| `online_web_client_count` | 在线 `web-*` 客户端数 |
| `online_cli_client_count` | 在线 `cli-*` 控制端数量 |
| `active_connection_count` | 活动远控连接数，host 与每个 guest 分别计数 |
| `online_duration_seconds` | 当前在线设备的本次在线时长合计 |

口径说明：累计在线、累计控制、累计被控时长已停止统计与返回；旧库对应列保留但不读写，新库不建列。时长单位秒。设备明细只在需要管理登录的 `/api/admin/*` 接口中返回。

<a id="build"></a>

## 从源码构建

CI 基线为 **Ubuntu 22.04，amd64 / arm64**。准备 Git、C++17 编译工具链与 [Xmake](https://xmake.io/guide/quick-start.html)（第三方 C++ 依赖由 Xmake 自动拉取），Linux 依赖与 CI 一致：

```bash
sudo apt-get update
sudo apt-get install -y ca-certificates git curl unzip build-essential

git clone https://github.com/raynex-labs/steerdesk-server.git
cd steerdesk-server
xmake f -c -m release -y
xmake b -vy steerdesk_server
```

首次构建前确认 `xmake --version` 可用。其他系统的配置项见 [xmake.lua](../xmake.lua)；Windows x64 的构建与打包见 [WINDOWS.md](WINDOWS.md)。调试：`xmake f -m debug` 切换，`xmake r -d steerdesk_server` 用调试器运行。

### 回归与集成测试

认证队列回归与旧协议 WSS 集成测试需要 Python 3、`websockets>=15` 与 `openssl` 命令：

```bash
xmake b credential_queue_test credential_server_fixture
xmake r credential_queue_test
# fixture 路径按当前平台、架构、构建模式替换
python3 tests/credential_server_integration.py \
  --fixture build/linux/x86_64/release/credential_server_fixture --clients 2100
```

测试在临时目录建立独立证书与数据库，覆盖：来源等待超过 15 秒、断线释放名额、队列到期、集中登录、停服与重启后再登录。所有登录执行真实 Argon2id 校验，模拟客户端不重试；TCP/TLS 握手并发限制 64，避免本机 listen 队列先溢出。集中登录用例会提高回环 IP 的来源额度，另有独立的来源限额用例。结果不代表默认配置允许同一 IP 接纳 2100 台设备，也不代表生产性能。

### 打包自己的运行镜像

Dockerfile **只打包已编译好的 Linux 二进制**。在与目标镜像同架构的 Ubuntu 22.04 环境完成 Release 编译，然后在仓库根目录：

```bash
# amd64；arm64 把 x86_64 换成 arm64
install -Dm755 build/linux/x86_64/release/steerdesk_server dist/steerdesk_server
sudo docker build -f docker/dockerfile -t steerdesk-server:local .
```

把 `.env.example` 复制为 `.env`，按 Compose 部署章节填写，`STEERDESK_IMAGE` 设为 `steerdesk-server:local`，然后：

```bash
sudo docker compose config -q
sudo docker compose pull coturn
sudo docker compose up -d --no-build
```

不用 Compose 直接跑二进制时，按 [main.cpp](../src/main.cpp) 的约定准备 `/var/lib/steerdesk/certs`、数据库与日志路径。注意 `STEERDESK_DATA_DIR` / `STEERDESK_LOG_DIR` 是 Compose 的宿主机挂载设置，不是二进制的路径参数；二进制也不会自动生成证书。

### CI 测试镜像

默认分支构建成功后发布多架构 `registry.cn-hangzhou.aliyuncs.com/raynex-labs/steerdesk-server:test`（tag 内容随构建更新）。测试环境可在 `.env` 设 `STEERDESK_IMAGE=registry.cn-hangzhou.aliyuncs.com/raynex-labs/steerdesk-server:test` 后按部署章节拉取启动；正式部署请用固定发布 tag。发布产物与镜像流程见 [CI 工作流](../.github/workflows/build.yml)。
