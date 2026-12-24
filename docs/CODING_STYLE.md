# Coding style

How the code is written. Layout follows the code around it:
2-space indent, 120 columns, `camelCase` functions, `trailing_` members, `kConstants`.

## Errors

- **Can fail, caller should say why** → `std::expected<T, std::string>`. The string is a sentence
  for the user, naming the file or device ("can't write ~/x.wav"). Used by file readers and
  writers, importers, exporters, plug-in scanning. `std::expected<void, std::string>` when there
  is nothing to return.
- **Mixer backends** → `std::expected<T, mixer::Error>` (types.hpp): a code the UI can act on
  (NotConnected, Unsupported, …) plus a message. See the contract in backend.hpp.
- **`std::optional<T>`** means *absence*, not failure: no such device, no value yet, not found.
- **`bool`** is for predicates (`matchDevice`, `isCatalogReply`), and for best-effort device
  writes where the caller has nothing to do on failure (`audio::setVolumeDb`, `audio::setMuted`:
  the next read shows the truth).
- **Ignoring a result** that could fail is written `(void)` and, unless obvious from the line,
  says why in a comment: `(void)session().set(...);  // the device echoes the change; a failure shows as no echo`.
- No exceptions across library boundaries. JSON parsing uses `nlohmann::json::parse(..., nullptr, false)`
  and checks `is_discarded()`.

## Settings files

- Written with `platform::writeFileAtomic`, read with `platform::readFile`.
- JSON: `nlohmann::ordered_json`, `dump(2) + "\n"`, so files diff well and keep their order.

## Threads

- `std::jthread` with a `stop_token`; waits use `std::condition_variable_any` with the token,
  so `request_stop()` wakes them. No hand-rolled `running_` flags.
- Clocks that tests need to move are injected (`AudioTape::useClock`), not slept on.

## Shared helpers

Look in libplatform before writing a small helper: text (`lower`, `trim`, `containsNoCase`,
`safeFileName`, `localTime`, `parseUnsigned`), levels (`dbToGain`, `gainToDb`, `meterFall`, `kSilenceDb`,
`kFaderOffDb`), clock (`steadySeconds`), paths (`prefDir`, `homeDir`, `tildePath`). Little-endian
byte helpers are in `platform/bytes.hpp`; Roland SysEx in libmidi `sysex.hpp`. On Linux, a sound
card's ALSA controls and its USB device in sysfs are in libmixer `alsa_card.hpp`; PipeWire's
pieces (connecting, the default metadata, node names) in libaudio `pipewire_graph.hpp`.

## Comments

Say what a thing is or why it is so, as it is now. No history ("was", "used to", "now"), no
run-together notes. A header comment describes the contract; the .cpp describes the how.
