# sunspec-mqtt-bridge

Reads a SunSpec inverter (e.g. SolarEdge) over Modbus TCP and publishes the
readings to MQTT. While the broker is down, readings are buffered in SQLite.

A C++17 learning project, built with an AI agent ([CLAUDE.md](CLAUDE.md)).

## Data flow

```mermaid
flowchart LR
  inv["SunSpec inverter<br/>Modbus TCP :1502"]
  subgraph reader["Reader thread"]
    client["ModbusClient<br/>libmodbus"] --> decode["SunSpec decode"] --> guard["Guard rails<br/>reachability, backoff,<br/>frozen/impossible values"]
  end
  queue["Bounded queue"]
  subgraph publisher["Publisher thread"]
    buffer["SQLite buffer<br/>newest first"] --> mqtt["MQTT client<br/>QoS 1, delete after PUBACK"]
  end
  broker["Mosquitto<br/>readings + retained status"]
  inv --> client
  guard --> queue --> buffer
  mqtt --> broker
```

## Build

Needs CMake, pkg-config and libmodbus (`apt install libmodbus-dev` or `brew install libmodbus`).

```bash
cmake --preset default && cmake --build --preset default && ctest --preset default
```

Presets `asan` (AddressSanitizer + UBSan) and `tsan` (ThreadSanitizer) build the same
tests with runtime checks. Static analysis: `run-clang-tidy -p build/default`.

## Decisions

| Choice | Why |
|---|---|
| Use a maintained library wherever one exists | Our code is only the domain logic: SunSpec, buffering, guard rails. |
| libmodbus for client and simulator | Replaced the hand-written socket layer and Modbus client the agent first proposed. |
| One RAII wrapper per C handle | The destructor closes it on every path; return codes become exceptions. |
| Drop the Modbus connection after any error except an exception reply | A late reply would otherwise be read as the answer to the next request. |
| nlohmann/json | Device strings end up in payloads; escaping by hand is error-prone. |
| Buffer drains newest-first (LIFO) | After an outage the current state arrives first; consumers order by `seq`. |
| Delete from buffer after PUBACK | At-least-once; consumers drop duplicates by `seq`. |
| Exceptions vs `std::optional` | A malformed block throws; a point the device doesn't implement is `nullopt`. |
| Refuse frozen or impossible readings | Untrustworthy data is never published as current; the retained status topic explains the gap. |

## SunSpec registers

SolarEdge: port 1502, unit id 1. Addresses are 0-based.

| Address | Content |
|---|---|
| 40000 | `SunS` marker |
| 40002 | Common model 1 (length 65): manufacturer, model, version, serial |
| 40069 | Inverter model 101/102/103 (length 50) |

"Not implemented": `0x8000` (int16, scale factor), `0xFFFF` (uint16, enum), `0` (acc32).

Sources: [SunSpec models](https://github.com/sunspec/models),
[pysunspec2](https://github.com/sunspec/pysunspec2/blob/master/sunspec2/mb.py),
[SolarEdge technical note](https://knowledge-center.solaredge.com/sites/kc/files/sunspec-implementation-technical-note.pdf).
