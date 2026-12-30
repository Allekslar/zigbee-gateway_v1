<!-- SPDX-License-Identifier: AGPL-3.0-only -->
<!-- Copyright (C) 2026 Alex.K. -->

# Post-mortem: the admin Web UI was unusable, and unauthenticated

A user report — *"the page sometimes loads and sometimes does not"* — turned out
to sit on top of five independent defects in four different layers. Two were
firmware resource bugs, one was a security hole that had been open since the
control plane was built, and two were mistakes made while fixing the first
three.

This is a companion to
[`POSTMORTEM_WIFI_HEAP_STARVATION.md`](POSTMORTEM_WIFI_HEAP_STARVATION.md),
which covers the earlier round that made the device reachable at all. That one
ends with the control plane answering its first request. This one covers making
it actually usable.

---

## 1. Summary

| | Before | After |
|---|---|---|
| Page load (4 resources, parallel) | **1 of 20** resources | 98 of 100 |
| Page load, real browser pattern | 13–15 s, often failing | **~1 s** |
| `refreshAll()` API calls | 1–2 of 5, rest cancelled at 4.00 s | **5 of 5, ~950 ms** |
| `GET /api/devices` with **no session** | **200 + live data** | 401 |
| Admin UI authentication | none existed | password + CSRF |

The five defects, in the order they had to be peeled off:

1. **MQTT held the heap hostage** while retrying forever against a broker that
   rejected it, starving TLS.
2. **Heap fragmentation**, not total free memory, was what actually failed the
   handshakes.
3. **19 legacy `/api/*` routes had no authentication at all** — and the bundled
   UI used only those.
4. *(self-inflicted)* An **inverted return check** stopped the web server from
   starting.
5. *(self-inflicted)* A **CSS specificity bug** left the login overlay on screen
   over a fully working application.

Plus one design mistake in the UI itself: issuing its API calls in parallel,
which on this device is slower than issuing them one at a time.

---

## 2. Defect 1 — MQTT starved the TLS server

### The measurement that found it

The web server failed under a browser-shaped load (four resources requested in
parallel) while answering the identical requests one at a time without trouble.
That asymmetry pointed at a resource, not at the HTTP layer.

Cutting MQTT out of `app_main()` — a two-line diagnostic, not a fix — settled it
in one flash:

| Configuration | Resources served |
|---|---:|
| MQTT running | **1 / 20** |
| MQTT not started | **20 / 20** |

### Why it happened

`CONFIG_ZGW_MQTT_USERNAME` and `_PASSWORD` were empty against a broker that
requires authentication, so every connection was refused:

```
W mqtt_client: Connection refused, not authorized
E hal_mqtt: MQTT error uri=mqtt://homeassistant.local:1883
```

`MqttBridge::start()` had already reported success by then, and it had claimed
its ~21 KB publication queue. The esp-mqtt client, its task and its transport
buffers stayed resident too. The bridge then retried every 45 seconds, forever,
holding all of it.

The Wi-Fi driver said exactly what that cost:

```
W (155782) wifi:m f null    ← x13, "malloc failed"
E esp_https_server: esp_tls_create_server_session failed
```

Same signature as the earlier post-mortem's Bug C. A different consumer, an
identical failure mode.

### The fixes

**The queue now follows the transport, not the bridge.** `start()` no longer
claims it; `handle_transport_connected()` does, and
`handle_transport_disconnected()` gives it back. Success of `start()` was never
evidence that a broker existed.

**A circuit breaker** (first version: 2 failures, no retry; replaced in Section 10) suspends the
transport after repeated failures and releases the client's own resources.
Retrying forever against a peer that has definitively refused is not resilience;
it is a leak with a timer.

**Reconnect backoff 45 s → 5 s** (`ZGW_MQTT_RECONNECT_TIMEOUT_MS`). This value
is not really about reconnection speed: it sets how long the bridge holds
memory before the breaker can act. At 45 s the device had a ~50-second window
after every boot where the web was measurably unusable.

### A wrong turn worth recording

The first version of the breaker did not work, and its log said it had:

```
W mqtt_bridge: MQTT transport suspended ... resources released
E mqtt_client: Client cannot be stopped from MQTT task     ← x2
```

esp-mqtt refuses `esp_mqtt_client_stop()` from inside its own event callback.
Both release calls failed silently while the log claimed success. The callback
now only raises a flag and the bridge's worker task — a different execution
context — performs the release and logs what actually happened.

**Lesson: a log line that reports an outcome must report the *result*, not the
intent.**

---

## 3. Defect 2 — fragmentation, not free memory

With MQTT fixed the web worked, but a page reload within two or three seconds
still hung for 10–15 seconds. Raising `max_open_sockets` from 4 to 8 made it
worse:

```
E esp-tls-mbedtls: mbedtls_ssl_setup returned -0x7F00   (ALLOC_FAILED)
```

A temporary heap probe explained why, and disproved the obvious theory:

```
idle:          free = 52 140    largest free block = 32 768
peak of load:  free = 11 388    largest free block =  1 504
after load:    free = 52 148    ← returns every time
```

**There was no leak.** Memory came back in full, every time. But at peak the
largest *contiguous* block had collapsed to 1.5 KB, so a handshake could not get
a buffer at any size even though 11 KB was free. Raising the socket count simply
bought more fragmentation.

The lever was allocation size, not socket count:
`CONFIG_MBEDTLS_SSL_IN_CONTENT_LEN` 8192 → 4096 → **2048**, plus
`MBEDTLS_DYNAMIC_BUFFER` so sessions release buffers between records.

| Configuration | Worst page load |
|---|---:|
| 8192-byte records, 4 sockets | 13.2 s |
| 2048-byte records, 6 sockets | **4.3 s** |

**Superseded, see Section 10.** 2048 turned out to break other TLS peers, and
`MBEDTLS_DYNAMIC_BUFFER` was never actually active during these measurements.

### Where the memory goes

Measured at each boot stage, for anyone who needs to find room later:

| Stage | Free | Consumed |
|---|---:|---:|
| `app_main()` entry | 206 832 | — |
| HAL adapter init (Wi-Fi) | 155 732 | −51 100 |
| `runtime.start()` (task stacks) | 134 732 | −21 000 |
| Wi-Fi association | 125 160 | −9 572 |
| Web server + TLS | 97 508 | −27 652 |
| Zigbee stack | 73 284 | −24 224 |
| settled idle | ~52 000 | −21 000 |

---

## 4. The throughput ceiling nobody had measured

**One TLS handshake costs ~0.4 s on this device**, and the HTTPS server performs
them one at a time. Everything else follows from that single number:

```
connect = 0.005 s     tls = 0.38 s     total = 0.49 s
```

- One page over **one reused connection**: ~1 s.
- One page over **five separate connections**: ~2 s, five handshakes deep.
- Reloading faster than every ~2 s exceeds capacity; requests queue and the
  client's own timeout starts cancelling them.

This reframed several earlier measurements as *overload tests rather than
defect reports*. An eight-request burst is roughly three times what loading this
page actually costs — it was measuring the ceiling, not a bug.

---

## 5. Defect 3 — the control plane had no authentication where it mattered

While fixing the above, an incognito window revealed something worse: it reached
the admin UI with no password at all.

The cause was structural. Two route families were registered on the same
production HTTPS listener:

| Family | Registered via | Authentication |
|---|---|---|
| `/api/v1/*` (20 routes) | `register_authenticated_uri_handler_v1()` | session + CSRF + capability |
| `/api/*` (19 routes) | bare `httpd_register_uri_handler()` | **none** |

`register_web_routes()` is called unconditionally, before the
`#if CONFIG_ZGW_PRODUCTION_PROFILE` block, so the unauthenticated family was
live in production. Confirmed against real hardware, with no cookie present:

```
GET /api/devices  → 200 {"revision":3,"device_count":0,...}
GET /api/network  → 200 {"revision":3,"connected":true,...}
GET /api/config   → 200 {"revision":3,"last_command_status":0,...}
```

And the bundled Web UI called **only** that family — every one of its eleven
endpoints. So the entire session, CSRF, capability, physical-presence and
enrollment apparatus S6 had built was bypassed by the interface the device
itself served. Anyone on the network could toggle devices, commission and remove
them, change Wi-Fi credentials and start an OTA.

The gap was *known* as an API-versioning item (`HTTP_API_V1.md` §4.1, legacy
mutations should return `410 Gone` in production) but **its security
consequence was written down nowhere.**

### The fix

`register_profile_scoped_uri_handler()` routes the legacy family through the
same wrapper as v1 in production, each route carrying its own capability
(`kReadStatus`, `kControlDevice`, `kCommissionDevice`, `kRemoveDevice`,
`kManageNetwork`, `kFirmwareAdmin`, `kRcpAdmin`). Development keeps the bare
registration: it serves plain HTTP, where a `Secure` session cookie cannot exist
at all, and gating it on one would make development impossible.

The UI gained a login gate: it renders nothing until
`GET /api/v1/auth/session` confirms a session, and attaches `X-CSRF-Token` to
every mutation from the one place all its requests already went through.

### One deliberate deviation

`kSessionCookiePath` was `"/api/v1"`, annotated *"plan #14, exact path"*. A
cookie scoped there is never sent to `/api/*`, so the newly-authenticated legacy
routes would have been permanently unreachable. It is now `"/api"` — still the
narrowest scope covering every authenticated route, still never sent to static
assets — with the reasoning recorded at the constant and a note to restore the
narrower value once plan #6 migrates the UI onto v1 and #7/#8 retire the legacy
surface.

---

## 6. Two self-inflicted defects

**An inverted return check.** A scripted edit replaced
`httpd_register_uri_handler(handle, &x)` with a helper returning `bool` but left
the surrounding comparison:

```cpp
if (register_profile_scoped_uri_handler(...) != ESP_OK) { return false; }
```

`ESP_OK` is `0`, so *success* (`true != 0`) returned failure. The web server
refused to start. It cost three flash cycles because the helper's own failure
log never fired — registration was succeeding. Route-group logging (kept, in
`web_routes.cpp`) found it in one.

**CSS specificity.** The login overlay would not disappear after a successful
sign-in:

```css
.login-gate { display: flex; }   /* mine */
[hidden]    { display: none; }   /* user agent */
```

A class selector outranks the UA's attribute rule, so `element.hidden = true`
had no visual effect. The application was running correctly the whole time —
the browser's network panel showed `login 200`, `session 200`, `devices 200` —
behind an overlay that would not go away. No server-side check could have caught
this; it was found from a user's screenshot.

---

## 7. The UI's own mistake: parallelism

`refreshAll()` issued its five API calls with `Promise.allSettled`. The browser
opened a connection per request, each needing its own 0.4 s handshake, serialized
on the device. Most were cancelled at exactly 4.00 s by the client's own poll
timeout.

Running them **in sequence** lets the browser reuse one kept-alive connection:
one handshake instead of five.

| | Parallel | Sequential |
|---|---:|---:|
| Time for 5 calls | > 4 s | **~950 ms** |
| Succeeded | 1–2 of 5 | **5 of 5** |

Parallelism is an optimisation only when the bottleneck is latency. Here the
bottleneck was a serialized, expensive handshake, so concurrency made it strictly
worse.

---

## 8. Verification

- Page load, browser pattern, reload every 2 s: **0.5–1.1 s**, worst 1096 ms.
- `refreshAll()`: **5 of 5 in ~950 ms**, no cancellations.
- Legacy routes with no session: **401**; with session: **200**; POST without
  `X-CSRF-Token`: **403**; with CSRF and Origin: **200**.
- Static assets remain public (the UI must load in order to offer a login).
- **109/109 host tests under ASan + UBSan**, zero leaks.
- Production + Flash-Encryption build clean; `CONFIG_ZGW_MQTT_TRANSPORT_ENABLED=n`
  build clean (that switch was itself broken — `mqtt_bridge.cpp` referenced
  `CONFIG_ZGW_MQTT_*` unguarded, so the documented way to disable MQTT did not
  compile).

---

## 9. Lessons

1. **A failure that appears under concurrency but not under sequence is a
   resource limit.** Do not look at the protocol layer first.
2. **Measure the peak, not the average.** Idle heap looked comfortable at 52 KB;
   the failure lived at 11 KB free with a 1.5 KB largest block.
3. **Free memory and *usable* memory are different numbers.** Track the largest
   contiguous block, or fragmentation will look like a leak that is not there.
4. **Success of `start()` is not evidence that a peer exists.** Tie resource
   ownership to the connection, not to the intent to connect.
5. **An infinite retry loop is a memory leak with a timer.** Give every retry
   path a circuit breaker.
6. **A log line must report the outcome, not the intent** — the first circuit
   breaker announced a release that had silently failed.
7. **Know the cost of one TLS handshake on the target.** Everything about client
   design follows from it; here it turned parallel fetching from an optimisation
   into a defect.
8. **Registering a route and authorising it are separate decisions, and the
   second one is easy to forget.** Prefer a registration API that cannot express
   "no authorisation" without saying so explicitly.
9. **A gap recorded as an API-versioning task can still be a live security
   hole.** File the consequence where a security reader will find it.
10. **Server-side tests cannot see a CSS bug.** Some classes of defect are only
    visible in the product a user actually touches.

---

## 10. Follow-up review (2026-12-25)

Reviewing the uncommitted fixes before merging them found that several were
themselves wrong. **The corrections below pass host tests and build cleanly, but
have not been measured on hardware**; every number in Sections 1-8 predates them.

| Problem | Correction |
|---|---|
| The breaker never retried: after a broker outage MQTT could stay off until reboot | After a cooldown of 1 to 5 minutes the client gets one new attempt, without limit (`mqtt_connect_breaker.hpp`) |
| esp-mqtt's task can exit without any event when memory runs out | A client that reports nothing for 2 minutes is replaced |
| A broker that accepts and then drops caused a full republish every few seconds | Sessions shorter than 30 s count as failed attempts |
| `SSL_IN_CONTENT_LEN=2048` applied to every TLS peer, including OTA servers | Back to 8192, as an upper bound rather than a per-session cost |
| `MBEDTLS_DYNAMIC_BUFFER` was silently dropped by Kconfig, because `SSL_VARIABLE_BUFFER_LENGTH` was also set | `VARIABLE_BUFFER_LENGTH` is off, so buffers really are allocated per record |
| `sdkconfig.defaults.esp32c6` pinned the MQTT backoff at 45 s, so the 5 s Kconfig default never applied to a clean build | Changed where it is pinned |
| With the 48-entry queue, nine or more devices never finished the first sync | Whole devices are staged and committed; the rest carry over |
| Failed publications, changes made while disconnected and power commands racing with a sync were lost | A message leaves the queue only after the MQTT client accepts it; a reconnect republishes everything |
| Discovery was published under `state_lock_`, which the MQTT callbacks also take: a possible deadlock | Published outside the lock, per device, resumable |
| OTA and the bridge could use and destroy the MQTT client concurrently | A mutex in `hal_mqtt.c`; OTA pauses MQTT, the bridge re-creates it |
| An unlimited MQTT outbox could exhaust the heap | Limited to 12 KB |
| `app.js` and `style.css` are cached as immutable under a fixed version | The version is now a hash of their content |
| The UI ignored a session ending while the page was open | It returns to the login form, and refreshes a stale CSRF token once |
| Wi-Fi network names were inserted as HTML: anyone in radio range could run script in the admin's session | Escaped, plus a Content-Security-Policy |

Known and still open: if the very first connection drops mid-way, some retained
topics of pre-v1 firmware are cleaned up only after the next reboot; certificate rotation allocates 45 KB in one block, more
than the largest free block measured at idle (32 KB), so on the device it probably
always answers 503; and an open page keeps its session from idling out. (Login
throttling and sign-out were added afterwards.)

Still to verify on the board: page load times and free heap with dynamic
buffers, recovery after a broker restart, an OTA download, and a complete
certificate rotation.
