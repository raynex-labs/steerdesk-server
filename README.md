# SteerDesk Server

自托管 SteerDesk 的服务端。一个进程承载全部核心服务：WSS 信令、设备注册与密码验证、在线状态跟踪、会话协调、临时 TURN 凭据签发，外加一套 Web 管理后台。

当前版本：**v1.0.0**

[English](README_EN.md) · [文档目录](docs/) · [问题反馈](https://github.com/raynex-labs/steerdesk-server/issues) · [LICENSE](LICENSE)

## 它负责什么

- **信令通道** — 基于 WSS，负责设备登录、会话建立与消息中转
- **设备管理** — 设备身份注册、密码验证、在线状态与会话信息，全部落在 SQLite
- **中继支持** — 按需签发短期 TURN 凭据；客户端优先 P2P 直连，直连不通时经 Coturn 中继
- **管理后台** — 浏览器访问 `/admin`，查看在线与日活指标、管理会话、导出或清理设备数据、发布客户端版本

配套组件：[SteerDesk 桌面客户端](https://github.com/kunkundi/steerdesk) · [SteerDesk Web 客户端](https://github.com/kunkundi/steerdesk-web-client) · [Coturn](https://github.com/coturn/coturn)（中继服务，Compose 部署时自动附带）

## 快速开始（Docker Compose）

前提：一台有公网 IP 的 Linux 主机（amd64 / arm64），已装 Docker Engine 与 Compose 插件。

**1. 准备部署目录，生成两份密钥**

```sh
mkdir steerdesk && cd steerdesk
cp env.example .env
openssl rand -hex 32   # 用作 COTURN_AUTH_SECRET
openssl rand -hex 32   # 用作 COTURN_STATELESS_NONCE_SECRET
```

**2. 编辑 `.env`，至少确认以下几项**

| 配置项 | 说明 |
| --- | --- |
| `EXTERNAL_IP` / `INTERNAL_IP` | 客户端可达的公网 IP；Coturn 绑定的本机 IP |
| `COTURN_AUTH_SECRET` / `COTURN_STATELESS_NONCE_SECRET` | 填入上一步生成的两份不同密钥 |
| `ADMIN_USERNAME` / `ADMIN_PASSWORD` | 管理后台账号，留空则关闭后台 |
| `STEERDESK_IMAGE` | 服务端镜像标签，按实际使用的镜像调整 |

完整变量与含义见 [.env.example](.env.example)。

**3. 放通端口**（防火墙与云安全组都要）

| 端口 | 协议 | 用途 |
| --- | --- | --- |
| `9099` | TCP | WSS 信令、HTTPS 状态与版本接口、后台 |
| `3478` | TCP / UDP | STUN / TURN |
| `50000`–`60000` | UDP | TURN 中继段 |

**4. 启动**

```sh
sudo python3 install-linux.py compose
# 或者手动执行：
sudo docker compose config -q && sudo docker compose pull && sudo docker compose up -d
```

**5. 验证**

```sh
sudo docker compose ps
curl --fail --cacert /var/lib/steerdesk/certs/steerdesk.hrids.com_root.crt \
  https://<服务器IP>:9099/stats
```

首次启动会自动建库；缺证书时按 `EXTERNAL_IP` 生成自签证书。`/stats` 无需登录，返回汇总指标。

## 其他部署形态

| 方式 | 默认信令端口 | 指南 |
| --- | --- | --- |
| Linux 原生（systemd） | 9090/TCP | [NATIVE.md](docs/NATIVE.md) |
| Windows 原生（x64） | 9090/TCP | [WINDOWS.md](docs/WINDOWS.md) |
| Docker Compose（上文） | 9099/TCP | [DEPLOYMENT.md](docs/DEPLOYMENT.md) |

所有文档：[部署](docs/DEPLOYMENT.md) · [管理后台](docs/ADMIN.md) · [日常运维](docs/OPERATIONS.md) · [原生 Linux](docs/NATIVE.md) · [Windows](docs/WINDOWS.md)

## 客户端接入

1. 信任服务端证书：把部署目录下 `${STEERDESK_DATA_DIR}/certs/steerdesk.hrids.com_root.crt` 导入每个客户端的信任库；使用域名部署时换成正式证书链
2. 桌面端：**设置 → 常规 → 自建服务配置**，填主机与信令端口，启用后保存；两端客户端必须指向同一台服务器
3. TURN 地址由服务端自动下发，客户端无需单独配置

证书细节与各平台信任命令见 [DEPLOYMENT.md](docs/DEPLOYMENT.md#clients)。

## 管理后台

配置了 `ADMIN_USERNAME` / `ADMIN_PASSWORD` 后，浏览器打开 `https://服务器:9099/admin`。可用页面包括运行概览、服务器资源、数据管理、风控、公告、客户端版本与系统设置；后台也可独立监听端口（`STEERDESK_ADMIN_PORT`）。功能与统计口径详见 [ADMIN.md](docs/ADMIN.md)。

## 运维要点

- 数据与日志默认在 `/var/lib/steerdesk`、`/var/log/steerdesk`；Windows 分别位于安装目录下的 `db` 与 `logs`
- 升级前备份 `.env`、`compose.yaml`、证书和数据库；密码摘要会在验证成功后自动升级，旧版本无法读取新摘要，回滚必须用升级前的备份
- 默认留存策略：日志 185 天、离线设备 180 天清理；信令连接上限 8,192 —— 这些是默认配置值，不代表吞吐上限

更多内容见 [OPERATIONS.md](docs/OPERATIONS.md)。

## 从源码构建

依赖：Git、C++17 编译器、[Xmake](https://xmake.io)。基线环境 Ubuntu 22.04（amd64 / arm64）。

```sh
xmake f -m release
xmake
```

回归测试按目标逐个运行，如 `xmake run presence_manager_test`、`xmake run device_retention_test`、`xmake run turn_credentials_test` 等（完整测试目标列表见 [tests/](tests/) 与 [DEPLOYMENT.md#build](docs/DEPLOYMENT.md#build)）。

依赖安装、测试说明与镜像打包见 [DEPLOYMENT.md#build](docs/DEPLOYMENT.md#build)。

## 许可

[LGPL-3.0](LICENSE)
