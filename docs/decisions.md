# Decisions

The choices behind the bridge, and what each one costs.

| Choice | Why |
|---|---|
| Maintained libraries: libmodbus, SQLiteCpp, Paho MQTT C++, CLI11 | Our code is only the domain logic: SunSpec, buffering, guard rails. SQLiteCpp and Paho are what a larger C++ project would use; libmosquitto is the lighter choice for a single small binary. |
| libmodbus for client and simulator | Replaced the hand-written socket layer and Modbus client the agent first proposed. |
| One RAII wrapper per C handle (libmodbus) | The destructor closes it on every path; return codes become exceptions. |
| Drop the Modbus connection after any error except an exception reply | A late reply would otherwise arrive in place of the answer to the next request. |
| Protobuf readings in zstd-compressed batches ([proto/reading.proto](../proto/reading.proto)), both libraries from the system | Size on a metered link: one reading is too short to compress, a batch of them is mostly repetition. Not FetchContent: building protobuf also builds Abseil, which takes minutes for every build preset. |
| At least once: a batch leaves the buffer only after its PUBACK, and is otherwise sent again whole | Consumers drop duplicates on (serial, time_ms), both in every reading. Not on `seq`: if the buffer file is lost, `seq` starts over. |
| Buffer drains newest first, and when full drops the oldest (and counts the drops) | After an outage the current state arrives first, and a long outage can't fill the disk. Consumers order by read time. |
| SQLite's default durability (no WAL with `synchronous=NORMAL`) | NORMAL can lose the last commits on a power cut, which breaks at-least-once; a sync every few seconds is cheap. |
| Paho without persistence or offline queue | SQLite is the one store, so a reading can't wait in two places and go out twice. |
| TLS through Paho and OpenSSL, checking both the CA and the host name; the bridge authenticates with a client certificate, not a password | Either check alone lets another server pose as the broker. A certificate gives each device its own revocable identity, and no secret appears on the command line. Each check has a test that fails without it ([tests/data/tls](../tests/data/tls/make.sh) holds throwaway test certificates). |
| Retained `online`/`offline` status, with `offline` as the will | Consumers can tell a quiet bridge from a dead one; the broker sends the will if the bridge dies without a clean disconnect. |
| Publisher tests run a real mosquitto; TSan suppressions only for Paho C ([tests/tsan.supp](../tests/tsan.supp)) | A fake broker can't show what a real one retains, or which QoS it delivers. The suppressed races are inside Paho C's own threads; our code is never suppressed. |
| Refuse frozen or impossible readings | Untrustworthy data is never published as current. Refused readings and Modbus errors go to the log; the retained status topic covers only the bridge's own online/offline. |
| An identical register block is frozen after 15 min while producing, or after 24 h in any state | Catches a Modbus stack that hangs while the inverter says it's sleeping. Trade-offs: an inverter that really sleeps for days (snow, maintenance) shows as frozen, and a hang that starts at night is caught only up to a day later. |
| Energy may only rise, and no faster than the inverter's max power | One corrupt read can't become the reference. An acc32 rollover, a `WH_SF` change or a swapped inverter also fails this, on purpose: refusing is safer than guessing. It doesn't recover on its own; a restart takes the next reading as the new reference. |
