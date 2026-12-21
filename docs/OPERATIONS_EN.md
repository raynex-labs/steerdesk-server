# Operations and Troubleshooting

[Back to project home](../README.md) · [中文](OPERATIONS.md)

**Contents**: [Logs and upgrades](#logs-and-upgrades) · [Device password verification](#device-password-verification) · [Device key login](#device-key-login) · [Reconnect credentials](#reconnect-credentials) · [Capacity and recovery tuning](#capacity-tuning) · [Retention and auto-cleanup](#retention) · [Backup and migration](#backup-and-migration) · [FAQ](#faq)

<a id="operations"></a>

## Logs and upgrades

### Reading logs

Run inside the configuration directory:

```bash
sudo docker compose ps
# Default log directory; substitute when STEERDESK_LOG_DIR is customized.
sudo sh -c 'tail -n 100 /var/log/steerdesk/steerdesk-server_$(date +%F).log'
sudo sh -c 'tail -n 100 /var/log/steerdesk/coturn/turn_$(date +%F).log'
```

Log layout: signaling logs go to `${STEERDESK_LOG_DIR}/steerdesk-server_YYYY-MM-DD.log` by the service process's local date; Coturn writes to `coturn/turn_YYYY-MM-DD.log` in the same directory. The container timezone defaults to UTC — pick date files that actually exist. The current Compose file disables Docker log copies (so capacity-rotated copies cannot bypass retention), and `docker compose logs` no longer shows these two services. To debug startup failures, run `sudo docker compose run --rm --service-ports steerdesk-server` in the foreground for startup output; stop the original signaling container first to avoid port conflicts.

### Connection diagnostics

For "the process is alive but clients cannot connect":

| Log | Key fields |
| --- | --- |
| `Connection capacity` | Configured / effective connection limit at startup, `fd_soft_limit`, reserved FDs; a warning appears when nofile reduces capacity |
| `Connection admission paused / resumed` | `blocked_by_*` distinguishes total connections, unopened-connection quota, FD quota, or FD sampling failure; records pause duration and retry-check counts |
| `Connection diagnostics` | First output ~5 seconds after startup, then every ~60 seconds and at shutdown: connections, FDs, backlog, cumulative errors |
| `Signal event loop delayed` | Recorded when the event loop's periodic check is delayed by at least 5 seconds |

Rate limiting: same-class alerts for admission pauses, accept / resource errors, pre-handshake failures, and event-loop delays emit at most once per 30 seconds; recovery logs pair only with emitted pause alerts. `*_total` counters accumulate since process start and are unaffected by rate limiting; `*_limit_checks_total` counts checks that triggered a limit, not rejected clients. `unopened` includes WebSockets not yet opened, plain HTTPS requests, and their cleanup phase. `fd_open` is measured when the log line is produced, `fd_estimated` is what admission checks use, and `fd_sample_age_ms` is the sample's age; `-1` means unavailable or unlimited. `expired_handles` and `oldest_unopened_ms` help spot stale or long-incomplete connections.

### Upgrade flow

Back up first, change the pinned image tag in `.env`, and use deployment files matching that version:

```bash
sudo docker compose config -q
sudo docker compose pull
sudo docker compose up -d --no-build
```

Note that `docker compose restart` only restarts existing containers — it does not apply changed environment variables or images.

## Device password verification

<a id="device-password-verification"></a>

### Password and digest format

Device passwords are always **6 characters from letters and digits**, generated with OpenSSL `RAND_priv_bytes()` and rejection sampling; salts use `RAND_bytes()` as an independent 16-byte random value. If the random source or Argon2id is unavailable, startup / operations are refused — no fallback to pseudo-random numbers or SHA-256.

Registration and password changes use **Argon2id v19 (19 MiB memory, 2 iterations, parallelism 1, 32-byte digest)**. `password_hash` stores the `argon2id$v=19$m=19456,t=2,p=1$` prefix plus the hex digest; `password_salt` stores the hex salt. Legacy salted-SHA-256 records upgrade atomically after successful verification, keeping the device ID and six-character password; legacy records never verified again are cleaned up with normal device retention. Caveats: hash upgrade does not invalidate old passwords or leaked backups — have users change passwords via the client when needed; an older server cannot verify upgraded records, so rollback requires a pre-upgrade backup.

### Auth queue and source quotas

Password computation runs on 2 dedicated worker threads by default, served by a bounded waiting queue that rotates per verified controller ID (or per source IP for unverified clients). Defaults: at most 4,096 accepted requests (including in-flight and awaiting-submission results), 256 per source; waiting requests occupy no compute threads; no database or failure-limiter locks are held while computing. Each connection keeps message order, and on completion the connection identity and credential snapshot are re-checked — stale results can neither overwrite a concurrent password change nor resurrect a deleted identity. Unknown devices, wrong old-format passwords, and corrupted records also run one Argon2id pass to flatten timing differences. OpenSSL provider support for these algorithms and parameters is validated at startup.

Source quotas cover registration, login, query, joining sessions, and new password-change computation: 60 starts per minute per verified controller ID / unverified source IP by default, with successful operations counted too; the old process-wide 300-per-minute quota is gone. Quota is only deducted once a free compute thread is obtained — queueing, disconnect cancels, and queue-full rejections never deduct early. An exhausted source waits server-side for the next window without blocking other sources. Queue-full or expired waits still return the original `Credential service busy` with `retry_after`; failure cooldowns are counted separately.

Accepted authentication requests may wait / execute for up to 600 seconds by default; queueing does not trigger the old 15-second unauthenticated disconnect, while connections that never submit a valid authentication request are still cleaned up at 15 seconds. Legacy clients receive the post-queue original login response without knowing the new protocol or `retry_after`. 600 seconds is a maximum retention, not a fixed wait; disconnects cancel pending requests. On restart, the retention window for recovering-session records extends with the authentication deadline so records are not cleaned while clients still queue.

Six-character passwords are inherently weak: source compute quotas plus the failure cooldowns below bound online guessing; the slow hash mainly raises offline-guessing cost after a database leak.

### Protocol behavior

- One successful login per WebSocket connection; further `login` requests return `Already authenticated` without registering, verifying, or updating presence. Re-login on a new connection. After a first failed login, retry on the same connection.
- `query_user_id_list` and `join_transmission` require a logged-in connection; joining also verifies the requester identity against the connection binding.
- Wrong device password and nonexistent device ID return identical replies — no device lists or connection credentials leak. Login and query keep `Authentication failed`; Join, for compatibility with released desktop clients, uniformly uses `reason: "Incorrect password"` and `error_code: "AUTHENTICATION_FAILED"` instead of distinguishing ID existence.
- The legacy empty-password Join (`ID@`) returns `Incorrect password` / `PASSWORD_REQUIRED` to open the password box: it neither checks device existence nor verifies the password nor consumes compute or failure quotas. The hint grants no session rights and neither clears nor extends cooldowns. New clients should collect the password before Join.
- Other Join rejections (cooldown, busy auth service, not logged in, remote unavailable) uniformly keep the legacy-recognizable `reason: "Remote unavailable"` so old clients stop waiting (the old UI shows the device offline). New clients read `error_code` first: `AUTHENTICATION_THROTTLED`, `CREDENTIAL_SERVICE_BUSY`, `CREDENTIAL_RATE_LIMITED`, `NOT_AUTHENTICATED`, or `REMOTE_UNAVAILABLE`, showing remaining seconds from `retry_after` when present and blocking early retries. Auth diagnostics count by error code; the empty-password hint is not an auth failure.

### Failure cooldowns

The counts and durations below are startup defaults, adjustable under **Risk controls → Auto password limits**. Failures count by initiator only — there is no total failure count for target A.

- **Verified controller B** (device key verification completed) tracks two dimensions: **5 failures on the B → A pair**, or **20 failures by B across all targets**. First threshold: wait **1 minute**; each subsequent cooldown followed by failure waits **2, 4, 8, 16, 32, 64, 128, 240 minutes**, capped at **4 hours**. B's main connection and all signed `C-B` sessions share B's budget; C connecting to A uses C's own budget, unaffected by B's failures.
- **Unverified sources** (legacy clients, web / CLI temporary identities, legacy-ID logins / first binding): **source IP → target ID** (5) and **source IP total** (20). Controller IDs in requests are not trusted; aliasing with `C-`, re-registering web / CLI, or reconnecting never resets IP counters. Unverified failures do not feed any verified controller's budget and do not block other IPs verifying the same legacy ID.

Cooldown behavior: during cooldown password verification is skipped entirely (correct passwords included), returning `Too many authentication attempts` (Join uses the compatible wording above), `error_code: "AUTHENTICATION_THROTTLED"`, and a `retry_after` in seconds. Blocked requests do not advance backoff steps or extend cooldowns. After each cooldown, one password verification per source / pair may be in flight at a time, preventing concurrent retries from buying extra guesses. Counts below threshold expire when the original 15-minute window lapses; counts and steps already in backoff persist until **30 minutes** after the most recent cooldown ends, restoring initial quotas only without new real failures in that window. Successful verification neither clears failure records nor extends their retention; reconnecting, changing controller IDs, or switching endpoints never resets backoff. Requests arriving during cooldown get the throttled reply immediately — no auth queue, no compute quota; queued requests re-check cooldown before computing, closing the window opened by other failures during queueing.

Related handling: manual actions use the dashboard [risk controls](ADMIN.md#设备风控) — timed restrictions per verified controller ID or source IP, plus inspecting and clearing automatic records. Controller rules restrict only B's outgoing password authentication; explicit IP rules cover all password authentication from that IP; legacy rules keyed on controlled device IDs are removed on upgrade while old IP rules remain. Existing remote sessions and signature login are unaffected by cooldowns. Verified devices' failure budgets, compute quotas, and queueing sources are independent; unverified clients behind one NAT still share the IP quota. Sources are TCP peer IPs (no port); request fields and `X-Forwarded-For` are not trusted. Explicit IP bans, challenge rate limits, and global connection / queue / memory caps all still apply — none of this promises immunity to resource-exhaustion attacks. With target-total restrictions removed, distributed guessing is countered by device signatures, per-IP registration rate limits, and source handling; new registrations consume the unverified IP's compute quota, so temporary IDs cannot reset budgets. Failure counters live in one process and reset on restart — multi-instance deployments need unified limiting. Source-total and source / pair records cap at 16,384 each; full tables reject new keys until entries expire. Administrator login keeps its independent fixed 15-minute policy.

### Registration and temporary identities

- Registration requires an explicit empty device ID (native client), `web` (web client), or `cli` (CLI controller). Logging in with a nonexistent or expired ID returns the unified authentication failure without auto-assigning a new ID; the client resets its local identity and registers anew.
- CLI sends `{"type":"login","user_id":"cli"}` on every start / new connection; success returns `{"type":"login","status":"success","user_id":"cli-xxxxxxxxx"}` (a 9-digit random suffix) with no local password or persistent reconnect credential; the same connection Joins directly with the assigned ID.
- Web / CLI temporary identities act only as controllers: they cannot create controlled sessions, change local passwords, or log in again with the assigned ID. Disconnecting the WebSocket releases remote sessions, deletes the temporary identity, presence, and history associations, and clears in-memory subscriptions — no offline device entries; today / yesterday daily-activity records persist. Abnormal disconnects get the same cleanup once the server detects closure or timeout.
- Deployment order: upgrade the server first, then enable the new CLI; the CLI will not fall back to registering a plain numeric device against an old server.

## Device key login

<a id="device-key-login"></a>

Upgraded desktop clients log in with Ed25519 challenge signatures; the server stores public keys in `devices.login_public_key`. New registrations bind the key when writing the ID and password digest; first binding for existing IDs needs a signature proof plus original-password verification, applied as a conditional update on the verified password record — existing keys cannot be overwritten. Successful binding revokes the old reconnect token; afterwards password login and token login return `DEVICE_KEY_REQUIRED` — no password computation, no failure-quota consumption. Remote Join still verifies the original connection password.

Protocol flow (reusing the existing WSS `login` entry):

1. Client sends `{"type":"login","user_id":"<ID or empty string>","device_key":{"version":1,"public_key":"<lowercase hex of the 32-byte public key>"}}`.
2. Server replies `login_challenge`: same `user_id`, `device_key_version: 1`, `nonce`, `password_required`. The random challenge is 32 bytes as lowercase hex, bound to the current connection, valid 10 seconds; challenges for the same ID across different connections never overwrite each other.
3. The client signs the compact JSON array `["steerdesk.device-login.v1", ID, public_key, nonce]` and sends `login` again with `nonce` and the 64-byte signature as lowercase-hex `signature` in `device_key`. First registration signs the empty ID; only `password_required: true` legacy migrations submit `ID@password`, and the signed ID still excludes the password.
4. The server consumes the challenge and verifies; key-bound IDs additionally require a public-key match. Success follows the standard login reply with `device_key_version: 1`. First registration still returns `newID@password`, other logins return the ID; signature login never issues legacy reconnect tokens.

Resources and limits: key-bound logins bypass the Argon2id queue, password source quotas, and failure cooldowns; invalid signatures lock no IDs. Challenges have a dedicated per-source-IP quota (120 per minute) with at most 16,384 pending challenges; a signature may be verified once, only against a valid challenge. TLS, connection counts, message queues, and total host resources still apply, and traffic from one egress shares the challenge quota.

Controller sessions use the same protocol: `user_id` and the ID inside the signed array are `C-B`, and the server checks B's bound public key; `password_required` is `false` and controller connections cannot register or bind keys. On success the verified B binds to that WSS connection and subsequent password authentication counts as B. The `C-B` name alone never confers B's identity.

Deployment and migration: deploy the server first, then upgrade desktop clients. Legacy clients and web / CLI temporary identities still connect under the unverified-IP policy; key-bound IDs and their `C-ID` no longer accept unsigned legacy logins, so those clients must upgrade. New desktop clients do not fall back to password login against old servers and never reset keys with passwords. Do not co-run or roll back to an old server that ignores key bindings — that reopens password login.

Client side: the desktop reuses the pairing private key in the cache directory's `identity.json`, signs login proofs in a separate protocol domain, and uploads neither the private key nor any trust list. Back up the ID / password cache and the private key; after key loss, restore the backup or clear the old ID cache and re-register. Expired-ID cleanup deletes the whole device record including the bound key — no orphan key records remain.

## Reconnect credentials

<a id="reconnect-credentials"></a>

Scope: identities that have not bound a device key, and clients without an application-auth callback.

Mechanism: native clients send `reconnect_version: 1` during registration or password login; success responses include `reconnect_token` (64-char lowercase hex of 32 secure random bytes) and `reconnect_expires_at` (Unix seconds). One valid credential per device with an absolute 30-day lifetime; the database stores only the SHA-256 digest, so verification survives server restarts. Clients without the field keep the original protocol.

Reconnect after a drop (the `user_id` contains only the device ID, never a password; existing session-resume and ICE-capability fields may accompany it):

```json
{"type":"login","user_id":"123456789","reconnect_version":1,"reconnect_token":"<64-char lowercase hex credential>","session_resume_version":1,"ice_config_version":1}
```

Success returns `status: "success"`, `reconnected: true`, `reconnect_version: 1`, and the original expiry, then updates presence, resumes sessions, and restarts heartbeat timing as usual. This path skips the Argon2id queue, consumes no password-compute source quota, and touches no password-failure counters; connection totals and message queues still apply. Credentials never rotate or extend; a lost response can be retried safely.

Boundaries: the credential only logs its own device in — it replaces neither the password for reaching other devices nor a remote-session ticket. Empty identities, `web`, `cli`, `web-*`, `cli-*`, and `C-*` never receive credentials. A subsequent password login supporting the new protocol replaces the old credential; password changes, device deletion, and expiry invalidate it. A logged-in device may send `{"type":"revoke_reconnect_credential"}` to revoke its own — the success response mirrors the `type` with `status: "success"` and keeps the connection open.

Failure handling: invalid credentials return `Authentication failed` with `reconnect_rejected: true`; the server never escalates to expensive password computation automatically. MiniRTC clients clear the credential on failure and fall back to one password login on the same connection; a second failure follows the original error path. Credentials live in memory per client-connection instance and survive disconnects and server restarts; exiting the app, recreating the instance, switching servers, or switching identities re-triggers password authentication without adding local plaintext credential files. New clients against old servers keep using the password protocol.

Diagnostics: `Connection diagnostics` adds `reconnect_success_total` and `reconnect_failed_total`; successful reconnects also count toward `login_success_total` and never increase `Credential diagnostics` compute counts.

## Capacity tuning

<a id="capacity-tuning"></a>

Configure in `.env` and recreate the signaling container:

| Setting | Default | Effect and range |
| --- | --- | --- |
| `STEERDESK_MAX_CONNECTIONS` | `8192` | Total signaling-connection cap, 1–65536; devices, `C-*` controllers, and incomplete connections all consume slots |
| `STEERDESK_NOFILE` | `32768` | Compose container FD limit; effective capacity also subtracts used and reserved FDs |
| `STEERDESK_AUTH_WORKERS` | `2` | Password-compute threads, 1–32; affects CPU, memory, and auth throughput |
| `STEERDESK_AUTH_QUEUE_CAPACITY` | `4096` | Total outstanding auth requests, 1–16384; raising it absorbs bursts, it does not speed up computation |
| `STEERDESK_AUTH_SOURCE_CAPACITY` | `256` | Outstanding requests per verified controller ID / unverified IP, 1–4096; keeps one source from filling the queue |
| `STEERDESK_AUTH_SOURCE_PER_MINUTE` | `60` | Auth starts per minute per verified controller ID / unverified IP, 1–6000; unverified clients share NAT quotas |
| `STEERDESK_AUTH_TIMEOUT_SECONDS` | `600` | Maximum auth deadline after admission, 15–900 seconds |
| `STEERDESK_ANNOUNCEMENT_INTERVAL_MS` | `250` | Minimum milliseconds between announcement-queue sends, 10–60000. Default: up to 4 catalog shards or legacy change notices per second; the new format sends up to 32 items per shard, and reconnect devices with valid caches skip the queue. |

Announcement sync: devices send `announcement_sync_version=2` at identity login with their full catalog's `catalog_id` and `catalog_revision`; matching values mean no announcement traffic afterwards. Missing or stale catalogs enter the queue shared with public announcement changes. Each shard carries only title, time, ID, and per-item version; details load by ID and version while still public. Legacy clients keep the paginated API.

Capacity estimation: 2,000 online devices do not need 2,000 auth threads — only operations that verify passwords (login, joining) use threads. Start with 2 threads and raise after measuring auth throughput on the target machine, so TLS, heartbeats, and the database keep their CPU. Each running Argon2id task costs ~19 MiB of algorithm memory; the waiting queue carries none. Concentrated password-based recovery takes roughly requests divided by the measured completion rate, further bounded by per-IP quotas; the queue deadline must cover the expected recovery time. When many devices share one egress, evaluate source queues, source quotas, and recovery deadlines together.

Other limits: existing `.env` values override new defaults (keeping `STEERDESK_MAX_CONNECTIONS=2048` does not become 8192 automatically). The server requests a TCP listen backlog of 4096, bounded by the OS limit; concurrently handled unopened connections remain capped at 128. These parameters serve signaling and restart recovery — they do not replace sustained online, concurrent-remote, or TURN bandwidth testing on the target machine.

The recent-handshake source-IP table caps at the larger of 4096 and the effective connection limit; the effective limit accounts for FD headroom. A full table rejects not-yet-recorded sources while recorded sources keep their own limits. During concentrated reconnects, watch `tracked_sources` and `source_tracking_limit` in the `Signal latency` log; increments of `source_tracking_rejections_total` are connection attempts rejected due to a full table for that period.

Observability: `Credential capacity` logs the effective auth configuration; `Credential diagnostics` logs `active`, `waiting`, `queue_full_total`, `source_full_total`, `expired_total`, `source_rate_waits_total`, and compute durations every minute. `Connection diagnostics` additionally tracks cumulative logins, auth failures, busy replies, cooldown replies, and auth timeouts. A steadily growing queue means processing cannot keep up; a growing `source_rate_waits_total` means source-quota waiting, which more threads cannot fix.

## Retention and auto-cleanup

<a id="retention"></a>

| Data | Default rule |
| --- | --- |
| Signaling and Coturn runtime / connection logs | Deleted once a closed file's last write is **185 days** old; split by day, never rotated early by size |
| Native-device presence, version / platform | Cleaned together once the device **and** its controller identity have been offline over **180 days**; skipped when either identity is online, was used within 180 days, or is referenced by an active / recovering session |
| Server-side historical device associations | Cleaned with expired devices; stale associations without a valid device state clean after **180 days** by update time; timestamp-less rows in old databases count from first upgrade |
| Native device IDs, login public keys, password salts and digests | Deleted in the same transaction as expired devices; legacy leftovers — identity rows without offline timestamps — count from first upgrade |
| Web / CLI temporary identities, presence, history | Deleted on disconnect; legacy leftovers and abnormally-exited offline records clean in batches without waiting 180 days; online identities and those referenced by active / recovering sessions are skipped |
| Controller daily-active dedup records | Today and yesterday only, Beijing time; deleted alongside admin-triggered history / identity cleanups, but not by normal disconnects or temporary-identity cleanup |
| Admin data-operation audits | Expire per `STEERDESK_LOG_RETENTION_DAYS` (default **185 days**) from record creation, deleted in batches |
| Subscriptions, admin sessions | Cleaned by the existing logout / disconnect / session-expiry rules; an expiring device's in-memory subscriptions go with it |

Adjustment: tune online under **Data management → Auto cleanup**; set startup defaults via `STEERDESK_LOG_RETENTION_DAYS=185`, `STEERDESK_OFFLINE_RETENTION_DAYS=180`, `STEERDESK_RETENTION_INTERVAL_SECONDS=3600` in `.env`. Days: 1–3650; interval: 60–86400 seconds. Empty values use defaults and invalid values block startup — they never mean "delete immediately" or "keep forever". The mixed logs contain network-security information; check statutory retention requirements before shortening — the defaults are not a compliance guarantee.

Scheduling: the first round runs ~5 seconds after start, then hourly by default. Each pass selects at most 200 expired devices (including controller identities) and 200 other expired associations, continuing ~5 seconds later when backlogged; failed transactions roll back and retry. Offline age counts from the last offline time and never deletes at exactly the deadline; newly registered identities without presence records count from registration, and admin "history-only" cleanups restart the clock at that operation. Actual completion depends on backlog and runtime state. Logs clean per whole file, so a file's first record may linger roughly a day past the deadline plus one check interval. Cleanup pauses while the service is stopped and resumes on start.

Temporary identities have their own backlog cleanup: up to 200 per batch, also starting ~5 seconds after startup and continuing every ~5 seconds while backlogged; watch `Temporary controller cleanup` logs for progress. Do not shorten `STEERDESK_OFFLINE_RETENTION_DAYS` for this — native-device identity retention is unchanged.

Cleanup scope: log cleanup touches only known files inside the configured log directory, including legacy `steerdesk-server-YYYYMMDD-HHMMSS[.N].log` and `coturn/turn_YYYY-MM-DD.log`; it never recurses into other directories, follows symlinks, or deletes the current signaling log. Keep that directory dedicated to this instance set, and monitor disk space plus `Retention cleanup` / cleanup-failure logs. A file-log initialization failure blocks startup. After an expired device is deleted, its ID and password stop working; coming back online requires resetting the local identity and registering with an empty device ID.

Erasure boundaries: SQLite enables `secure_delete` and attempts a non-blocking WAL checkpoint after deletes — this is not secure erasure of filesystem snapshots, backups, or the underlying media. Expiry for backups, external log platforms, old containers, and their log copies is the deployer's responsibility; this program never scans or deletes them. Recreate containers on upgrade to apply log settings, and dispose of old copies per your retention obligations; update privacy-policy terms once production retention actually takes effect.

## Backup and migration

Back up `.env`, `compose.yaml`, and `certs/` plus `db/` under `${STEERDESK_DATA_DIR}` — the backup contains secrets and the device database. The example uses default paths and packs after stopping the service (remote connections drop meanwhile):

```bash
sudo docker compose stop
backup_file="steerdesk-backup-$(date +%Y%m%d-%H%M%S).tar.gz"
sudo tar -czf "$backup_file" .env compose.yaml -C /var/lib/steerdesk certs db
sudo docker compose up -d --no-build
```

Migration: restore the matching files on the target server, verify mount directories and permissions, then start. When the public IP / domain changes, update certificates and client addresses too. For deployments with custom data directories, point `.env`'s `STEERDESK_DATA_DIR` and `STEERDESK_LOG_DIR` back at the original directories.

## FAQ

| Symptom | Where to look |
| --- | --- |
| Configuration validation fails | Required IPs and both secrets filled; deployment files all from one Release |
| Certificate generation / database write fails | Signaling logs; mount paths writable. The default image runs as root — only adjust UID/GID when changing the container user and similar cases |
| Coturn cannot bind the address | `INTERNAL_IP` belongs to a host NIC; port not taken by another process |
| Client TLS errors | Root-certificate trust, certificate validity, IP / domain match; changing the IP never updates an existing certificate |
| Connected to server but peer offline | Both ends on the same server; controlled peer running; correct current ID copied |
| P2P fails and relay unavailable | Client relay option, client versions, shared-secret consistency, TURN and media ports open |
| Dashboard disabled / login fails | Both admin variables passed through; container recreated; HTTPS in use |
