# "EmPasse".

This the git repo that hosts EmPasse, a hackathon project developed by the so-called, "Hot Fridge Corporation™️ Department©️®️."

> Note: Those are faux legal bindings. 

## [PROBLEM STATEMENT.]

Urban traffic congestion often causes severe response delays for emergency vehicles, as traffic signals lack real-time awareness of approaching EMVs. Conventional systems rely on reactive siren detection/manual overrides, leading to delayed clearances, a lack of coordination across consecutive junctions, and zero event logging. [According to joint assessments by AIIMS (JPNATC) & NITI Aayog](https://timesofindia.indiatimes.com/india/immediate-medical-help-can-avert-50000-road-accident-deaths-gadkari/articleshow/123705138.cms), nearly 30% of all trauma-related road deaths, greater than 50,000 annually, occur due to these delays in and missing the "Golden Hour", with 81% of urban accident victims unable to reach a hospital within that critical period.

## [SCOPE.]

Currently, the project is scoped out to include the following things:

### 1. Backend (FastAPI, SQLite)

- [ ] **[M]** FastAPI project skeleton, `uvicorn` run script, health endpoint
- [ ] **[M]** SQLite schema: vehicles, junctions, routes, events, audit_log
- [ ] **[M]** REST endpoints: create trip, get route, list junctions, get events
- [ ] **[M]** WebSocket channel pushing live vehicle position and junction state to the UI
- [ ] **[M]** Config via environment variables (Gemini key, Mapbox token, ntfy topic, MQTT host)
- [ ] **[M]** Input validation with Pydantic models on every endpoint
- [ ] **[S]** MQTT client: publish junction commands, subscribe to node status
- [ ] **[S]** Simple role check (dispatcher vs viewer) so the demo shows access control
- [ ] **[C]** Docker Compose for backend + Mosquitto so anyone can run it in one command
- [ ] **[C]** Basic request logging and error handler returning clean JSON

### 2. Routing (A* on a real graph)

- [ ] **[M]** Download the OSM graph for the demo area with OSMnx
- [ ] **[M]** Implement A* (own implementation, not just a library call) with a distance-based heuristic
- [ ] **[M]** Edge cost = base travel time + delay estimate + signal penalty
- [ ] **[M]** Map signalised junctions in the graph to the demo junction IDs
- [ ] **[M]** Return the route as an ordered list of junction IDs plus a GeoJSON line for the map
- [ ] **[S]** Re-route when the vehicle leaves the planned path (deviation reset)
- [ ] **[S]** Congestion factor per edge (simulated feed, clearly labelled as simulated)
- [ ] **[S]** Compare A* against plain Dijkstra on the same trips (shows the heuristic helps)
- [ ] **[C]** Time-of-day weights from recorded or simulated historical data
- [ ] **[C]** Unit tests: known start/end pairs, blocked road, unreachable node

### 3. Priority and decision logic

- [ ] **[M]** Deterministic priority scorer (vehicle class, severity code, ETA) with documented weights
- [ ] **[M]** Conflict handling: two emergency vehicles at one junction get a clear winner and a hold for the other
- [ ] **[M]** Cross-traffic safety: yellow and all-red clearance before any emergency green
- [ ] **[M]** Fail-safe: on any fault, junction hands control back to normal operation
- [ ] **[M]** Every decision written to the audit log with inputs, output and who or what decided
- [ ] **[S]** Unit tests for the scorer, including ties and missing fields
- [ ] **[C]** Simple "what-if" endpoint: change a weight and replay a scenario

### 4. AI layer

#### 4a. Gemini priority advisor

- [ ] **[M]** Prompt that returns strict JSON (priority recommendation + short reason)
- [ ] **[M]** Schema validation on the response; reject anything malformed
- [ ] **[M]** Hard timeout (1 to 2 s) with automatic fallback to the deterministic scorer
- [ ] **[M]** Log every disagreement between AI and rule
- [ ] **[S]** "AI vs rule" panel in the UI showing both answers side by side
- [ ] **[S]** Fixed set of test scenarios to check the advisor does not give unsafe advice
- [ ] **[C]** Cache identical requests to save quota

#### 4b. Learned delay model

- [ ] **[S]** Generate training data from a simple traffic simulation (label it as simulated)
- [ ] **[S]** Train a small model (scikit-learn gradient boosting) to predict junction delay
- [ ] **[S]** Feed predictions into the A* edge weights
- [ ] **[S]** Report error versus a naive baseline, honestly, including where it fails

#### 4c. Voice control

- [ ] **[S]** Whisper speech-to-text (local model if possible, so it works offline)
- [ ] **[S]** Gemini turns the transcript into a structured command (destination, severity)
- [ ] **[S]** Read the command back to the user and require confirmation before dispatch
- [ ] **[S]** Voice can only set destination and severity, never override safety logic
- [ ] **[S]** Do not store recordings
- [ ] **[C]** Test with siren and traffic noise and with at least two accents

#### 4d. Multilingual alerts

- [ ] **[C]** Fixed alert templates with fill-in slots (vehicle, direction, ETA)
- [ ] **[C]** Translate templates once with Gemini, get a native speaker to review, then cache
- [ ] **[C]** Mark any free-text translation as "unverified"

### 5. Notifications (ntfy.sh, temporary)

- [ ] **[M]** `Notifier` interface with one implementation (`NtfyNotifier`) so it can be swapped later
- [ ] **[M]** Send an HTTP POST to a topic with title, message, priority and tags
- [ ] **[M]** Use a long random topic name; send no personal data
- [ ] **[M]** Trigger: alert on-route officers when ambulance ETA drops below a threshold
- [ ] **[M]** De-duplicate alerts (no repeat spam for the same vehicle and officer)
- [ ] **[M]** Log every send in the audit log
- [ ] **[S]** Acknowledge flow: recipient confirms, backend records it
- [ ] **[S]** Label clearly in the UI: "demo transport, to be replaced by authenticated SMS or push"
- [ ] **[C]** Failure handling: retry once, then log and carry on without blocking the system

### 6. Frontend (vanilla JS, Mapbox GL JS)

- [ ] **[M]** Mapbox GL JS map centred on the demo area (public token restricted by URL)
- [ ] **[M]** Draw the planned route and animate the ambulance along it
- [ ] **[M]** Show each junction's state (normal, pre-clearing, green for ambulance, holding)
- [ ] **[M]** Live updates through the WebSocket
- [ ] **[M]** 3D buildings layer and camera that follows the ambulance
- [ ] **[S]** Event timeline panel (decisions, alerts, replay drops)
- [ ] **[S]** "AI vs rule" panel from section 4a
- [ ] **[S]** Metric display: seconds saved per signal vs baseline
- [ ] **[S]** Voice button with confirmation dialog
- [ ] **[C]** Language switcher for alert text
- [ ] **[C]** Mobile-friendly layout for the officer view

### 7. Embedded (PlatformIO, C++)

- [ ] **[M]** PlatformIO project with environments for `esp32` and `native` (tests on a laptop)
- [ ] **[M]** Keep logic in a separate library from hardware code so it is unit testable
- [ ] **[M]** nRF24L01+ driver working with a PA/LNA module (the bare chip is too weak)
- [ ] **[M]** Fixed 32-byte frame layout documented in `/docs`
- [ ] **[M]** Ambulance unit: GPS read, ETA calculation, periodic beacon
- [ ] **[M]** Junction node: receive, validate, decide, drive LEDs
- [ ] **[M]** LED model of a signal (never connect to a real signal)
- [ ] **[M]** Watchdog and fail-safe: on fault, return to normal cycle
- [ ] **[S]** Received-power threshold fence with TX power chosen per junction
- [ ] **[S]** Relay: Node A forwards the original frame to Node B if B is on the filed path
- [ ] **[S]** Off-path nodes ignore relay frames
- [ ] **[S]** Serial debug output and a status display on the junction node
- [ ] **[C]** Third node to show a longer relay chain
- [ ] **[C]** Measure per-hop relay latency with timestamps and put the number on a slide

### 8. Security

- [ ] **[M]** AES-128-CCM (authenticated encryption) using the ESP32 hardware AES
- [ ] **[M]** Rolling counter as part of the nonce, tracked **per vehicle** at each junction
- [ ] **[M]** Persist the counter in NVS so a reboot does not reopen a replay window
- [ ] **[M]** Reject any frame whose counter is not newer than the last accepted one
- [ ] **[M]** Log `REPLAY DROPPED` and show it in the UI (demo moment)
- [ ] **[S]** Per-device keys derived from a master key (not one shared key)
- [ ] **[S]** Enable ESP32 flash encryption and secure boot (or document why not)
- [ ] **[S]** SHA-256 hash chain for the audit log; HMAC-SHA-256 on backend-to-edge messages
- [ ] **[S]** Handle the case where a vehicle unit restarts and its counter resets
- [ ] **[C]** Short threat-model page: spoofing, replay, jamming, key extraction, and what is not covered
- [ ] **[C]** Use correct wording everywhere: SHA-256 is a hash, AES is the encryption

Among other things.

---
