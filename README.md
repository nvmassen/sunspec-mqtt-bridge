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
    buffer["SQLite buffer<br/>newest first"] --> mqtt["MQTT client<br/>zstd protobuf batches,<br/>QoS 1, delete after PUBACK"]
  end
  broker["Mosquitto<br/>readings + retained status"]
  inv --> client
  guard --> queue --> buffer
  mqtt --> broker
```

## Build

Needs CMake, pkg-config, libmodbus, SQLite, protobuf and zstd, plus mosquitto for the tests
(`apt install libmodbus-dev libsqlite3-dev libprotobuf-dev protobuf-compiler libzstd-dev mosquitto`
or `brew install libmodbus protobuf zstd mosquitto`; macOS ships SQLite).

```bash
cmake --preset default && cmake --build --preset default && ctest --preset default
```

Presets `asan` (AddressSanitizer + UBSan) and `tsan` (ThreadSanitizer) build the same
tests with runtime checks. Tests run 8 at a time; each publisher test starts its own broker on a
free port. Static analysis, our files only: `run-clang-tidy -p build/default "$PWD/(src|sim|tests)/"`.

TSan matches the suppressions in [tests/tsan.supp](tests/tsan.supp) by function name, so it needs
a symbolizer. GCC's TSan has one built in; with Clang on Linux, install `llvm` and put
`llvm-symbolizer` on `PATH`, or every Paho race is reported.

## Usage

All settings are flags; `--help` lists them with their defaults. Two are required:

```bash
build/default/sunspec-mqtt-bridge --host 192.168.1.50 --max-power-w 5000 --mqtt tcp://localhost:1883
```

This reads the inverter every 5 s, buffers in `bridge.db`, and every 60 s sends what is
buffered to `sunspec/readings`. Ctrl-C or SIGTERM stops it; unsent readings stay in the file and
go out on the next run. A batch is zstd-compressed protobuf ([proto/reading.proto](proto/reading.proto));
to read one:

```bash
mosquitto_sub -t sunspec/readings -C 1 -N | zstd -dc | protoc -I proto --decode=sunspec_bridge.Batch proto/reading.proto
```

## Decisions

| Choice | Why |
|---|---|
| Use a maintained library wherever one exists | Our code is only the domain logic: SunSpec, buffering, guard rails. |
| libmodbus for client and simulator | Replaced the hand-written socket layer and Modbus client the agent first proposed. |
| One RAII wrapper per C handle (libmodbus) | The destructor closes it on every path; return codes become exceptions. |
| Drop the Modbus connection after any error except an exception reply | A late reply would otherwise arrive in place of the answer to the next request. |
| Protobuf readings, sent in zstd-compressed batches ([proto/reading.proto](proto/reading.proto)) | Size on a metered link: one reading is too short to compress, a batch of them is mostly repetition. Every reading carries serial and read time, every batch its send time. Consumers dedupe on (serial, time_ms). |
| A batch is acknowledged, and deleted, as a whole | One PUBACK per batch; if it doesn't come, the whole batch is sent again and consumers drop the duplicates. |
| Protobuf and zstd from the system, not FetchContent | Building protobuf also builds Abseil, which takes minutes for every build preset. |
| Buffer drains newest-first (LIFO) | After an outage the current state arrives first; consumers order by read timestamp. |
| Delete from buffer after PUBACK | At-least-once: consumers drop duplicates by device serial and read timestamp, both in every payload. Not by `seq` alone: if the buffer file is lost, `seq` starts over. |
| Bounded buffer drops the oldest when full, and counts the drops | A long outage can't fill the disk, and the current state survives it. |
| SQLite's default durability (no WAL with `synchronous=NORMAL`) | NORMAL can lose the last commits on a power cut, which breaks at-least-once; a sync every few seconds is cheap. |
| SQLiteCpp over the SQLite C API | What a larger C++ project would use: RAII, transactions and exceptions come with the library, so our own code stays domain logic. |
| Paho MQTT C++ | The Eclipse reference client, used in larger C++ projects. libmosquitto is the lighter choice for a single small binary. |
| Paho without persistence or offline queue | SQLite is the one store, so a reading can't wait in two places and go out twice. |
| Retained `online`/`offline` status, with `offline` as the will | Consumers can tell a quiet bridge from a dead one; the broker sends the will if the bridge dies without a clean disconnect. |
| Publisher tests run a real mosquitto | A fake broker can't show what the real one retains, or which QoS it delivers. |
| TSan suppressions for Paho C ([tests/tsan.supp](tests/tsan.supp)) | Races inside Paho C's own threads; each entry names the report. Our code is never suppressed. |
| Exceptions vs `std::optional` | A malformed block throws; a point the device doesn't implement is `nullopt`. |
| Refuse frozen or impossible readings | Untrustworthy data is never published as current. Refused readings and Modbus errors go to the log; the status topic covers only the bridge. |
| An identical register block is frozen after 15 min while producing, or after 24 h in any state | Catches a Modbus stack that hangs while the inverter says it's sleeping. Trade-offs: an inverter that really sleeps for days (snow, maintenance) shows as frozen, and a hang that starts at night is caught only up to a day later. |
| Energy may only rise, and no faster than the inverter's max power | One corrupt read can't become the reference. An acc32 rollover, a `WH_SF` change or a swapped inverter also fails this, on purpose: refusing is safer than guessing. It doesn't recover on its own; a restart takes the next reading as the new reference. |

## SunSpec registers

SolarEdge: port 1502, unit id 1. Addresses are 0-based. It serves one Modbus TCP client at a
time, so a second poller on the same inverter causes read failures.

| Address | Content |
|---|---|
| 40000 | `SunS` marker |
| 40002 | Common model 1 (length 65): manufacturer, model, version, serial |
| 40069 | Inverter model 101/102/103 (length 50) |

"Not implemented": `0x8000` (int16, scale factor), `0xFFFF` (uint16, enum), `0` (acc32).

Sources: [SunSpec models](https://github.com/sunspec/models),
[pysunspec2](https://github.com/sunspec/pysunspec2/blob/master/sunspec2/mb.py),
[SolarEdge technical note](https://knowledge-center.solaredge.com/sites/kc/files/sunspec-implementation-technical-note.pdf).
Grid limits: [Synergrid C10/11 ed. 2.3](https://www.synergrid.be/images/downloads/Technical_prescription_C10-11_ed2-3_20241017_tekst_EN.pdf), Annex C.1 Table 8.
