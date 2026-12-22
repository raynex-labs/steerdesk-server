# Admin Dashboard Guide

[Back to project home](../README.md) · [中文](ADMIN.md)

**Contents**: [Enable and pages](#admin) · [Separate admin port](#separate-port) · [Resources and connection limits](#resources-and-connection-limits) · [Runtime settings](#runtime-settings) · [Authentication risk controls](#risk-controls) · [Client releases](#client-releases) · [Daily-active metric](#daily-active-controllers) · [UI and login](#ui-and-login) · [Device data requests](#device-data-requests)

## Enable and pages

<a id="admin"></a>

Set both `ADMIN_USERNAME` and `ADMIN_PASSWORD` in `.env`, then run `sudo docker compose up -d --no-build`. Setting only one leaves the dashboard disabled. Open **`https://server-address:9099/admin`** in a browser and sign in after trusting the certificate.

On wide screens the navigation sits on the left; on narrow screens it moves to the top and scrolls horizontally. Pages support direct URLs, refresh, and back / forward; unauthenticated visitors see the login page first and land on the target page after signing in. `/admin` defaults to the overview page.

| Page (path) | Function |
| --- | --- |
| Overview (`/admin/overview`) | Online metrics, client lists, active-session management |
| Server resources (`/admin/resources`) | Host and signaling-process metrics, effective connection limit |
| Data management (`/admin/data`) | Device-record query, export, cleanup |
| Risk controls (`/admin/risk`) | View and manage password-authentication restrictions |
| Announcements (`/admin/announcements`) | Edit and publish announcements |
| Client releases (`/admin/releases`) | Publish per-platform client versions, notes, and download links served at `/api/version` |
| Settings (`/admin/settings`) | Refresh preferences, connection limits, auth queue, ICE/TURN, admin sessions |
| About (`/admin/about`) | Server version, project summary, license, links |

Key points on the overview page:

- **Top metrics**: current online counts for desktop, mobile (iOS / Android), web, and CLI; today's and yesterday's daily-active controllers; active connections shown separately.
- **Client Presence**: lists online PCs by default with PC / mobile / web / CLI switches. Mobile clients are identified by the reported `ios` / `android` platform. Combine platform and version filters with Online / Controlled / Offline / All, search by ID, sort, and paginate. Filter options come from all reported records of the current type; statistics and pagination follow the filters. Controlled counts and shows only devices currently being controlled, once each.
- **Details**: expands to version, platform, current online and controlled duration, and the remote peer.
- **Active Sessions → Disconnect**: disconnects the selected session after confirmation; the devices themselves stay online.
- **Device data requests**: query the database summary by exact device ID, export JSON, or clean up offline-device data.
- **Refresh / Logout**: manual list refresh / sign out.

## Separate admin port

<a id="separate-port"></a>

Keeping the original `.env` through an upgrade continues to share the port — client and admin URLs stay unchanged. To isolate the dashboard (using a version and `compose.yaml` that support it), keep the existing admin credentials and add:

```dotenv
STEERDESK_ADMIN_PORT=9100
STEERDESK_ADMIN_BIND=127.0.0.1
```

Apply with `sudo docker compose up -d --no-build steerdesk-server`; native deployments put the same variables into the service process environment and restart. Restarting the signaling service briefly interrupts existing connections. Constraints: the admin port must differ from the signaling port; the bind address defaults to loopback and accepts an IPv4 / IPv6 address of the machine; an invalid or conflicting port, or a failed bind, makes the service exit with an error. Emptying `STEERDESK_ADMIN_PORT` and restarting restores the shared port — check public access rules beforehand.

Division between the two listeners:

| Entry point | Serves |
| --- | --- |
| Original signaling port | Client WSS and the public `/stats`, `/api/stats`, `/api/version`; admin pages, static assets, and `/api/admin/*` return 404 |
| Separate admin port | HTTPS admin pages, static assets, admin API; keeps login and CSRF validation, rejects WebSocket upgrades |

Both ports share the TLS certificate. Use a hostname matching the certificate and reach `https://admin-host:9100/admin` via localhost, an SSH tunnel, or a restricted management network. Behind a reverse proxy, point the restricted management upstream at the new port and keep the public signaling entry on the original port. After switching, verify: the admin entry signs in, the original port's `/admin` returns 404, and its `/stats` still returns 200.

Implementation notes: the separate port has its own I/O threads, a 16-connection quota, and reserved write-queue slots; public statistics and dashboard queries use separate read threads and SQLite connections. When signaling connections or handshakes hit their limits, administrators can still sign in, view resources, and adjust the signaling limit. Admin writes and signaling state changes still execute serially; host resource exhaustion, database stalls, or dashboard saturation can still time out.

## Resources and connection limits

The resources page shows: host CPU, signaling-process CPU (one core = 100%), available and total memory, process RSS, receive / transmit rates of the default IPv4 NIC, open file descriptors, and signaling connections. On Linux this reflects the process-visible host and network namespaces. Rates need two consecutive samples; a freshly opened page or unsupported metric shows `—`. All values are returned only through authenticated admin endpoints.

Submitting an integer in **Settings → Adjust connection limit** applies it to signaling immediately and stores it in the database. The first upgrade keeps `STEERDESK_MAX_CONNECTIONS`; **Restore startup defaults** clears the override. The page shows the live effective limit and its source (dashboard override / valid environment variable / built-in default) and notes when the file-descriptor budget caps it. Lowering the limit below the current connection count leaves existing connections working; new ones wait for the count to fall naturally.

If the port is still shared and connections are so full the dashboard cannot open, run this over SSH on the production host against **the same database in use** (substitute the real database path inside the data volume; value range 1–65536, `0` restores the startup default; the server reads it at the next maintenance pass, typically ~5 seconds; values beyond the FD budget are capped by it):

```sh
sqlite3 -cmd '.timeout 3000' /var/lib/steerdesk/db/steerdesk-server.db 'UPDATE server_runtime SET max_connections=22528 WHERE id=1;'
```

## Runtime settings

Each form shows effective values and their source. Saving updates only changed fields; overrides are written to SQLite and survive restarts. **Restore startup defaults** clears that group's override and returns to the startup environment variables or built-in values. If another administrator changed the same group, the page asks for a reload.

| Dashboard location | What it adjusts and when it takes effect |
| --- | --- |
| Settings → Handshake limits | Global concurrency, per-IP concurrency, per-minute handshakes — effective from the next admission. The per-IP pair targets sources with ≥20 failures per minute and >80% failure rate. |
| Settings → Auth queue | Total capacity, per-source capacity, per-source starts per minute, new-request timeout. Admitted jobs keep their original deadline; raising the timeout widens the restart-recovery window. Worker count is a startup parameter. |
| Settings → ICE / TURN | Lists effective addresses per server group with sources. **Edit addresses** (**Add addresses** when empty) adds or removes entries by protocol, host, port, and TURN transport. One TURN host:port may check both UDP and TCP; the effective list then shows two entries. When an override is active, expand to see startup defaults. Addresses in one group must share the same secret. Saved addresses and TTL apply to the next issuance: deployed nodes keep deployment-side secrets, new nodes use the deployment-side default. Coturn listener settings remain deployment-side. |
| Settings → Admin sessions | Lifetime 1–168 hours, default 8, applies to the next login. |
| Announcements → Delivery | Minimum milliseconds between sends, effective from the next scheduled send. |
| Data management → Auto cleanup | Log/audit retention days, offline-device retention days, check interval — from the next cleanup round. Shortening the offline window (including restoring a shorter default) first shows how many identities currently qualify, then asks for confirmation; the actual cleanup re-filters by online and session state at run time. |
| Risk controls → Auto password limits | Source and source→target failure thresholds (1–1,000 each), initial and maximum cooldowns (1–86,400 seconds each). Changes keep existing counters; cooling records keep their original expiry. |

## Risk controls

<a id="risk-controls"></a>

The risk page (`/admin/risk`) shows total failures per controller / source IP and per “source → target” failure counts, thresholds, and remaining wait. **There is no total failure count for controlled peer A and no global password cooldown keyed on A.** The page refreshes every 5 seconds with search, filters, and pagination.

- **Add restriction**: pick a controller ID or source IP, set a duration and optional reason; adding again for the same subject updates the rule. Durations run 1 minute to 30 days, up to 4,096 active rules; single IPv4 / IPv6 addresses are supported.
- **Controller ID**: the original ID of B after completed device-key verification, without the `C-` prefix. Restricts password queries / connections initiated by B but not other devices connecting to B. An old client claiming `C-B` does not count as verified and is treated by source IP.
- **Source IP**: an explicit IP rule restricts all password authentication from that IP — old-ID logins, first key binding, and password authentication of verified controllers; signature login is unaffected. The IP is the TCP peer address; client-supplied values are not trusted.
- **Clear**: clearing a controller or IP removes its manual rules, total failure records, and all source→target records together; clearing a single pair does not reset the source total. In-flight verifications keep their concurrency quota, but failures started before clearing do not restore old counters. Controller and IP rules are cleared independently.

Signature login of key-bound devices, valid legacy reconnect credentials, existing sessions, and administrator logins are unaffected. Manual rules persist; automatic counters live in the process and reset on restart. Upgrades keep legacy IP rules and **remove legacy rules keyed on controlled device IDs**, without converting them into controller rules.

API: `GET /api/admin/risk` supports `search`, `scope=all|controller|ip|pair`, `kind=all|manual|auto`, `offset`, 50 per page; manual and automatic states of one source merge under the manual rule. `POST /api/admin/risk` requires an admin login, JSON, and `X-SteerDesk-CSRF` (from `/api/admin/data-session`):

```json
{"action":"restrict","scope":"controller","target":"123456789","duration_seconds":3600,"reason":"repeated password attempts"}
```

Clear with `{"action":"clear","scope":"controller","target":"123456789"}`; IP rules use `scope: "ip"`; pair records accept only `clear`, submitting the GET's `scope: "pair"` and original `target` verbatim. The legacy `scope: "device"` is no longer accepted. Successful operations record the administrator, action, type, and subject; rules are re-checked before enqueueing, before computing, and before completing authentication.

Compatibility: un-upgraded clients still share the source-IP limit and may affect each other behind one NAT; upgraded verified controllers get independent failure budgets and auth-queue source quotas; explicit IP rules and global resource caps still apply. With the target-total restriction removed, distributed and multi-identity guessing must be countered by registration rate limits and source handling.

## Client releases

<a id="client-releases"></a>

The client releases page keeps release records per platform (Windows / macOS / Linux / Android / iOS / HarmonyOS / Web / CLI). Each record holds a version, release notes, a download link, and a minimum supported version, stored in the SQLite `client_releases` table; saving the same platform and version updates that record. The server stores metadata only — installers stay on your own hosting.

- **Publish**: save with "Publish as the platform's latest release" checked and clients receive that record. A platform has at most one published release; publishing another withdraws the previous one.
- **Withdraw**: save the currently published record with the box unchecked to leave the platform without a public version. The record stays in the list and can be published again at any time.
- **Delete**: removes one record. Deleting the published record removes the platform from public results immediately.
- Versions are limited to 64 bytes of letters, digits, and `.` `-` `_` `+`, with at least one digit. The download link may be empty or an `http://` / `https://` URL; release notes are limited to 4000 bytes.

`GET /api/version` requires no session, is always served on the signaling port (including when the separate admin port is enabled), and reflects writes without a restart:

```json
{
  "platforms": [
    {
      "platform": "windows",
      "latest_version": "1.0.1",
      "min_supported_version": "1.0.0",
      "download_url": "https://download.example.com/steerdesk-1.0.1.exe",
      "release_notes": "Fixes remote session recovery",
      "published_at": 1766361600
    }
  ]
}
```

`published_at` is when the record was last saved (Unix seconds). An empty `min_supported_version` disables the minimum-version check; comparisons happen on the client, the server only reports fields. Responses carry `Cache-Control: no-store` and `Access-Control-Allow-Origin: *`; with nothing published the body is `{"platforms":[]}`.

## Daily-active metric

<a id="daily-active-controllers"></a>

Days are **natural days in Beijing time (UTC+8)** starting at 00:00, independent of the host timezone. A successful join into a remote session counts: desktop and mobile deduplicate by device ID (`C-` identities roll up into the original device); web and CLI deduplicate by temporary `web-*` / `cli-*` IDs, and a new ID can count again. Login, presence, or failed authentication alone does not count. The metric counts clients, not distinct users, and does not confirm established media transport.

Edge behavior: the day's tally survives connection end; connections spanning midnight are attributed to the new day by a ~5-second maintenance task. Restart preserves collected data; sessions awaiting recovery count toward the new day only after a successful rejoin or mutual recovery confirmation. Legacy clients without recovery credentials are recovered compatibly from the stored remote relationship plus both sides re-logging in within the window, and the day is credited retroactively — this cannot confirm media transport and grants the reconnecting socket no new permissions. Sessions with recovery credentials still require both peers to report liveness. Unconfirmed sessions display "recovering", count toward neither active connections nor the new day, and are cleaned up after a timeout. First enablement starts collecting at that moment with no backfill: earlier dates show `—` and the first day is marked partial. Only today and yesterday are kept; older records are removed at startup and day rollover. `/api/admin/stats` and `/api/admin/overview` expose `stats.daily_active_controllers` with per-type counts and collection coverage; the public `/api/stats` keeps its fields.

CLI: uses a temporary `cli-xxxxxxxxx` ID and can act only as a controller; the dashboard tracks CLI online counts and daily activity separately, `device_kind=cli` filters it, and the public stats add `online_cli_client_count`. Upgrades extend the daily-activity table's type constraint and keep existing desktop / mobile / web records and the collection start time. Web / CLI temporary identities, presence, and history are destroyed on disconnect with no offline entries; today / yesterday records persist. Legacy and abnormally-exited offline temporary records are cleaned in batches.

## UI and login

<a id="ui-and-login"></a>

**List layout**: active sessions display as "controller → controlled device", with direct / relayed / unreported-path labels next to each controller ID; recovering controllers show a recovering count; sessions whose ID differs from the controlled device ID are listed separately; disconnecting a session disconnects all controllers inside it. On mobile, search and type switches remain while platform / version / sort collapse into a **Filter** button showing the selected count; devices and sessions use compact lists, primary buttons are at least 44px tall, metric numbers scale with width, and data-management records become cards on narrow screens.

**Refresh**: overview and resources load once on open and update via the refresh button; **Settings** can enable auto-refresh at 5 / 10 / 15 / 30 / 60 seconds, stored per browser and synced across the dashboard's tabs; enabled, it refreshes only while the page is visible, and overview online time updates every second.

**Sessions**: admin sessions live in memory with an 8-hour default lifetime; a server restart requires re-login. The dashboard uses HTTPS login cookies.

**Login throttling**: 5 failures from one source IP within 15 minutes, or 20 total across all sources, triggers a 15-minute cooldown from the threshold moment. Wrong username and wrong password share the budget; switching usernames, cookies, or connections does not reset it, and successful logins do not clear unexpired failures. During cooldown credentials are not verified and no session cookies are issued — the API returns `429 too_many_login_attempts` with a `Retry-After` header and a `retry_after` JSON field in seconds, the page shows the wait, rejected requests do not extend the cooldown, and existing admin sessions stay valid. Sources are TCP peer IPs; `X-Forwarded-For` and body-supplied sources are not trusted, so users behind one NAT / proxy share the quota. Dashboard throttling is independent of device password throttling, lives in the process, and resets on restart; multi-instance deployments need unified throttling at a trusted gateway or shared store.

**Front-end assets**: sources live in [src/admin/web](../src/admin/web), served as `/steerdesk-server/admin` in the container. To customize `STEERDESK_ADMIN_WEB_DIR`, also pass it explicitly in the Compose `environment` and mount the directory — adding it only to `.env` does not reach the container. Restart the service after changing front-end assets to refresh the cache.

**Upgrade notes**: deploy the new server binary / image together with the matching dashboard assets, and remove legacy `STEERDESK_GEOIP_*` settings and unused API keys from the deployment environment. Existing databases keep working; their historical geo columns (if present) are no longer read or written.

## Device data requests

<a id="device-data-requests"></a>

In **Data management → Device data requests**, enter the original device ID (without the `C-` prefix) and a request reference free of personal information, e.g. `REQ-2026-001`. The query matches exactly that ID and its `C-` identity and reports: whether an identity record exists, status, version / platform, history-association count, today / yesterday daily-activity records, and active / recovering session counts. Queries and exports never return passwords, salts, hashes, or other devices' identifiers. The JSON export is a device summary of the current database: sessions include only role and start time, associations only counts — not a full connection history or a database backup.

Export and cleanup both require re-entering the **admin password** and confirming that the requester's authority and request scope have been verified. The checkbox records the administrator's confirmation of a manual review — the system does not prove device ownership; a public device ID or a shared remote-access password alone does not establish authority. Request references accept letters, digits, hyphens, and underscores, up to 64 characters — no names, emails, passwords, or review materials.

Cleanup previews first, then selects a scope, re-enters the device ID, and confirms:

- **History only**: deletes the device's and its controller identity's presence, version / platform, history associations where either side matches, and the device's daily-activity records (summaries decrease accordingly). Device ID and password digest survive; the original access credentials keep working.
- **History plus identity**: additionally deletes the device registration with its password salt and hash. The original identity becomes invalid; a reconnecting client goes through the original registration flow and may receive a new device ID. Continued use generates new data.

Prerequisites: the device and its controller identity offline, no active or recovering sessions. The dashboard's "disconnect session" does not take a device offline — exit the client or cut its signaling connection first; otherwise the API returns `409 device_busy`. Operations run serially with signaling writes on one work queue and re-check state and preview version inside the database transaction; if data changed after the preview, the API returns `409 stale_preview` — query again. Cleanup also removes related in-memory subscriptions, network info, and password-change result caches without touching other devices' identities or statistics.

APIs and safeguards: `GET /api/admin/data-session` returns the current admin session's CSRF token; `POST /api/admin/device-data/query|export|cleanup` require a valid admin session, JSON and the `X-SteerDesk-CSRF` header on POST, and admin-password re-verification for export / cleanup. Five accumulated password re-verification failures pause for one minute, shared across all admin sessions. Cleanup uses parameterized SQL, atomic transactions, and preview-version checks; more than 10,000 associations or sessions rejects the operation — exports are never silently truncated and deletions never partially execute. Database work has a one-second SQL budget; on timeout it fails and rolls back — query to confirm the state before retrying.

Audit: successful queries, exports, and cleanups commit in the same transaction as their `admin_data_audit` record; if the audit cannot be written, no data is returned and no cleanup commits. Records keep the time, administrator name, request reference, action, scope, and deletion counts — never the target device ID, IP, passwords, or data snapshots. Audit rows expire per `STEERDESK_LOG_RETENTION_DAYS` (default 185 days). Store the manual review materials behind each request reference securely yourself, with an appropriate retention period.

**Scope limits**: exports exclude legacy geo fields, runtime subscriptions, logs, and backups; cleanup deletes legacy geo fields remaining in the affected database rows but does not scan or delete logs, backups, snapshots, copies on external log platforms, or client-local records. The UI and APIs state this explicitly. When fulfilling a user's complete data request, handle those stores separately as applicable — a successful tool run does not mean every copy is gone. Export files download only to the administrator's browser; the server keeps no copy. Verify recipients before delivery and handle the files with care.
