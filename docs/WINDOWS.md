# Windows x64 原生部署（无 Docker）

[English](WINDOWS_EN.md)

Windows 包内含 WSS 信令、HTTPS 状态接口与管理后台。两端可直连时直接运行 `steerdesk_server.exe` 即可；需要中继时可在同一台主机跑原生 Coturn，或复用已有 TURN 节点。本次在 Windows 11 x64 验证；旧版 Windows Server 的兼容下限还需在对应系统上确认。

## 第 1 步：解压并准备证书

从带 `steerdesk_server-windows-x64.zip` 的 Release、对应 Windows CI 构件获取安装包，或按文末从源码打包。以下 PowerShell 示例假设 ZIP 在当前目录、目标是一个**新的空目录**——先收紧目录权限（服务器私钥、数据库、中继配置都放这里），授权当前运行账户、SYSTEM 与本机管理员：

```powershell
$dir = 'C:\SteerDeskServer'
New-Item -ItemType Directory -Path $dir -ErrorAction Stop | Out-Null
$sid = [Security.Principal.WindowsIdentity]::GetCurrent().User.Value
icacls $dir /inheritance:r /grant:r "*${sid}:(OI)(CI)F" '*S-1-5-18:(OI)(CI)F' '*S-1-5-32-544:(OI)(CI)F'
if ($LASTEXITCODE) { throw 'Failed to set directory permissions' }
Expand-Archive -LiteralPath .\steerdesk_server-windows-x64.zip -DestinationPath $dir
Set-Location $dir
```

证书二选一：

- **域名**：建 `certs` 子目录，把覆盖信令域名的 PEM 证书链、无口令 PEM 私钥分别放到 `certs\steerdesk.hrids.com_bundle.crt` 与 `certs\steerdesk.hrids.com.key`。文件名固定，域名随意。
- **IP**：把下面示例 IP 换成两端实际访问的地址，在装有 Git for Windows 的机器上运行随包脚本；也可在别的机器用 Bash + OpenSSL 生成后把三个文件放进服务器的 `certs`。正常服务只需要解压包和证书。

```powershell
$serverIP = '203.0.113.10'
if (Test-Path .\certs) { throw 'Keep existing certificates or use a new directory' }
& "$env:ProgramFiles\Git\bin\bash.exe" ./generate_certs.sh $serverIP certs
if ($LASTEXITCODE) { throw 'Certificate generation failed' }
```

自签证书只把 `steerdesk.hrids.com_root.crt` 分发到客户端并导入其运行账户信任库。例如 Windows 当前用户：`certutil -user -addstore Root .\steerdesk.hrids.com_root.crt`；以系统服务身份连接的客户端要在管理员终端导入本机信任库（去掉 `-user`）。

## 第 2 步：启动并验证信令

在解压目录运行 `.\steerdesk_server.exe 9090`，或建任务启动它。

启用后台：启动前在同一 PowerShell 窗口设好下面的变量，启动后访问 `https://你的主机:9090/admin`——服务直接读进程环境变量。要[独立管理端口](ADMIN.md#separate-port)可加 `$env:STEERDESK_ADMIN_PORT = '9100'`（默认只监听回环）。

```powershell
$env:ADMIN_USERNAME = 'admin'
$env:ADMIN_PASSWORD = ([PSCredential]::new('admin', (Read-Host 'Admin password' -AsSecureString))).GetNetworkCredential().Password
```

```powershell
.\steerdesk_server.exe 9090
```

默认端口 TCP 9090。程序固定在 exe 所在目录读 `certs\` 与 `admin\`，创建 `db\steerdesk-server.db` 与 `logs\`。保留窗口，Ctrl+C 正常停止。另开一个 PowerShell 验证：下面示例用 curl 的地址映射在本机校验 TLS（IP 换成证书里的地址）。生成的私有 CA 不提供吊销服务，示例允许 Schannel 在吊销信息不可用时继续，同时仍校验证书链与地址：

```powershell
Set-Location C:\SteerDeskServer
$serverIP = '203.0.113.10'
curl.exe --fail --retry 5 --retry-connrefused --ssl-revoke-best-effort --cacert .\certs\steerdesk.hrids.com_root.crt --connect-to "${serverIP}:9090:127.0.0.1:9090" "https://${serverIP}:9090/stats"
```

受信任域名证书直接开 `https://你的域名:9090/stats`；成功返回含 `online_device_count` 的 JSON。为需要访问的客户端放通 Windows 防火墙与云安全组的 TCP 9090。控制端与被控端都在 **设置 → 常规 → 自建服务配置** 填相同主机与端口，启用并保存。

已有 Nginx 时，可把支持 WebSocket Upgrade 的 HTTPS 上游指向本服务，客户端填代理域名与端口；TCP 443 可同时承载 WSS 与后台，中继端口见下一节。

## 第 3 步：两端无法直连时启用 Coturn

示例用 Coturn **4.19.2** 官方 Windows x64 包：在该版本的 [MSVC 构建](https://github.com/coturn/coturn/actions/runs/43912376384)中下载 `coturn_msvc-v143-x64-OFF`，解出其中的 `coturn_windows_msvc.zip` 到 `C:\SteerDeskServer\coturn`（保留 `bin` 内的 DLL）。构件过期可参考[该 tag 的构建命令](https://github.com/coturn/coturn/blob/4.19.2/.github/workflows/msvc.yml)自行编译。已有独立 Coturn 只需配下面的信令环境变量。

首次部署在受限安装目录内生成共享密钥与配置：`$publicIP` 填客户端可达的公网 IPv4，`$localIP` 填本机网卡 IPv4（公网 IP 直接在网卡上时两者相同）：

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

保留 Coturn 窗口；在**信令服务**窗口按 Ctrl+C 停原进程，设置变量再启动。两个进程用同一共享密钥，客户端凭据由信令服务签发：

```powershell
$env:COTURN_PUBLIC_HOST = '203.0.113.10'
$env:COTURN_PORT = '3478'
$env:COTURN_AUTH_SECRET = ((Select-String '^static-auth-secret=(.+)$' .\turnserver.conf).Matches[0].Groups[1].Value)
.\steerdesk_server.exe 9090
```

防火墙、安全组、NAT 放行 Coturn 的 **3478/TCP、3478/UDP、50000–60000/UDP**，NAT 保留中继端口号。在无法直连的两个网络间建远控，WebRTC 所选候选对出现 `relay` 即中继生效。

排错：Coturn 日志报绑定错误 10013 或分配不了中继端口时，用 `netsh interface ipv4 show excludedportrange protocol=udp` 查 Windows 保留端口，给 `min-port`–`max-port` 换足够的可用端口，并同步调整防火墙与 NAT。

## 常驻、升级与源码构建

- **开机自启**：任务计划程序用专用账户建「系统启动时」任务，勾「无论用户是否登录都要运行」，关闭运行时长限制。程序填 `steerdesk_server.exe`、参数为端口、起始目录为安装目录；用中继时给 Coturn 单独建任务，起始目录为配置所在目录、参数 `-c turnserver.conf`。注意 Coturn 4.19.2 在测试中不识别带盘符的绝对配置路径，会回退默认配置。持久环境变量配置给运行账户，或用仅该账户与管理员可读的启动脚本设置；交互式 PowerShell 的 `$env:` 只在该进程及子进程有效。
- **升级**：停实例，备份整个 `db\`、`certs\` 与中继配置，替换 exe 和同版本 `admin\`，再检查 `logs\`、`/stats` 与一次客户端连接。
- **源码构建**：需 Visual Studio 2022 C++ 工具链、Windows SDK、Git、Xmake 3.1.1。仓库根目录 PowerShell 运行；产物在 `build\steerdesk_server-windows-x64.zip`。

```powershell
xmake f -p windows -a x64 -m release --runtimes=MT -y
xmake b -y steerdesk_server
python -m pip install pyinstaller==6.16.0 pywin32==311
.\windows\package.ps1
```
