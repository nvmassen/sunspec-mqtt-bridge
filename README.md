# sunspec-mqtt-bridge

Reads a SunSpec inverter (e.g. SolarEdge) over Modbus TCP and publishes the
readings to MQTT. While the broker is down, readings are buffered in SQLite.

A C++17 learning project, built with an AI agent ([CLAUDE.md](CLAUDE.md)).

## Build

```bash
cmake -S . -B build && cmake --build build && ctest --test-dir build
```

## Decisions

| Choice | Why |
|---|---|
| C libraries (POSIX sockets, libmosquitto, SQLite) | What embedded Linux ships; packaged for arm64. |
| One RAII wrapper per C handle | The destructor closes it on every path; return codes become exceptions. |
| nlohmann/json | Device strings end up in payloads; escaping by hand is error-prone. |
| Own Modbus TCP client | Only function code 03 is needed; client and simulator share the framing. |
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
