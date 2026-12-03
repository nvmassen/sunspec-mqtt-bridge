# sunspec-mqtt-bridge

Reads a SunSpec inverter (e.g. SolarEdge) over Modbus TCP and publishes the
readings to MQTT. While the broker is down, readings wait in memory, then in SQLite.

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
    buffer["Buffer: memory, then SQLite<br/>oldest first"] --> mqtt["MQTT client<br/>zstd protobuf batches,<br/>QoS 1, delete after PUBACK"]
  end
  broker["Mosquitto<br/>readings + retained status"]
  inv --> client
  guard --> queue --> buffer
  mqtt --> broker
```

## Build

Targets 64-bit Linux, arm64 first (Cortex-A53-class gateways); x86_64 is tested too.

Needs CMake ≥ 3.25, pkg-config, libmodbus, SQLite, protobuf, zstd and OpenSSL, plus mosquitto for the tests
(`apt install libmodbus-dev libsqlite3-dev libprotobuf-dev protobuf-compiler libzstd-dev libssl-dev mosquitto`
or `brew install libmodbus protobuf zstd openssl@3 mosquitto`; macOS ships SQLite). On macOS, point
CMake at OpenSSL 3 with `-DOPENSSL_ROOT_DIR=$(brew --prefix openssl@3)` on the first `cmake --preset`.

```bash
cmake --preset default && cmake --build --preset default && ctest --preset default
```

Presets `asan` (AddressSanitizer + UBSan) and `tsan` (ThreadSanitizer) build the same
tests with runtime checks. Tests run 8 at a time; each publisher test starts its own broker on a
free port. Static analysis, our files only: `run-clang-tidy -p build/default "$PWD/(src|sim|tests)/"`.

CI ([.github/workflows/ci.yml](.github/workflows/ci.yml)) runs every preset with GCC and Clang
on Ubuntu 24.04, arm64 and x86_64, plus clang-format and clang-tidy 18, the reference versions: newer ones may
report more.

TSan needs `llvm-symbolizer` on `PATH` to match [tests/tsan.supp](tests/tsan.supp); GCC builds one in.

## Usage

All settings are flags; `--help` lists them with their defaults. Two are required:

```bash
build/default/sunspec-mqtt-bridge --host 192.168.1.50 --max-power-w 5000 --mqtt tcp://localhost:1883
```

This reads the inverter every second and every 2 s sends what is buffered to `sunspec/readings`.
Unsent readings wait in memory, up to a day's worth (`--memory-rows`), then in `bridge.db`; a crash
loses those in memory. Ctrl-C or SIGTERM stops it; unsent readings are written to the file and
go out on the next run. For a broker over TLS, use `--mqtt ssl://broker.example:8883`; the
broker's certificate must be for that host and signed by a system CA or the one in `--ca-file`.
The bridge proves who it is with `--client-cert` and `--client-key`; user names and passwords
aren't supported, since a password flag would show in the process list.
A batch is zstd-compressed protobuf ([proto/reading.proto](proto/reading.proto));
to read one:

```bash
mosquitto_sub -t sunspec/readings -C 1 -N | zstd -dc | protoc -I proto --decode=sunspec_bridge.Batch proto/reading.proto
```

## Decisions

Why each library and guard rail, with the trade-offs: [docs/decisions.md](docs/decisions.md).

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
