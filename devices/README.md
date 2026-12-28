# Device files

A device file describes a Modbus device as data, so that a new device or a
new firmware revision needs no code change. libbwctmb combines the registers
of a device file into as few Modbus requests as the device allows and decodes
them into a JSON object; writable values are written with a JSON object of
the same form. Programs using them:

- mb_mqttbridge publishes the values under `<maintopic>/data` and takes
  commands from `<maintopic>/cmd`.
- mb_tcpclient reads them with `device_read` and writes the JSON object from
  stdin with `device_write`.

## Where device files are found

Every `*.json` file of two directories is loaded:

1. `/usr/local/share/bwctmb/devices`: the files shipped with libbwctmb. An
   update overwrites them, so don't change them here.
2. `/usr/local/etc/bwctmb/devices`: your own files.

A file in the second directory replaces a shipped file with the same name.
It can include the shipped file, to change or add a few points (see
`include` below). A file with a different name that matches the same vendor
and product takes precedence over the shipped one, for that device only. Two
files in the same directory that match the same device are an error, except
that an exact name takes precedence over a regular expression.

The list can be replaced, later directories take precedence: in
mb_mqttbridge with `"device_dir"` in the main config, a directory or a list
of directories,

```json
"device_dir": ["/usr/local/share/bwctmb/devices", "/home/me/devices"]
```

in mb_tcpclient with one or more `-f dir` options.

A device uses the file whose `match` contains its vendor and product, as
reported by the device or set in the device config. A device config can also
name a file directly with `"device_file"`, for example to test a modified
file:

```json
{ "address": 3, "maintopic": "home/io88", "device_file": "/home/me/io88-test.json" }
```

```sh
mb_tcpclient -D '{"device_file": "/home/me/io88-test.json"}' 192.168.1.10 502 3 device_read
```

mb_mqttbridge logs a device without a device file once as unsupported and
reports it as offline.

mb_mqttbridge loads and checks all files before it daemonizes. Any error stops
it with a message that names the file and the point: an unknown key, a
missing group, an invalid type and so on.

## Format

The ETH-IO88 as an example (shortened):

```json
{
	"_comment": "keys starting with _ are ignored",
	"match": {"vendor": "Bernd Walter Computer Technology", "product": ["ETH-IO88", "ETH-IO88F"]},
	"limits": {"max_gap": 0, "write_functions": [5, 6]},
	"points": [
		{"name": "input", "table": "discrete", "addr": 0, "count": 8},
		{"name": "output", "table": "coil", "addr": 0, "count": 8, "writable": true},
		{"name": "pwm_value", "table": "holding", "addr": 0, "count": 8, "writable": true},
		{"name": "counter", "table": "input", "addr": 0, "count": 8, "type": "u64", "words": "lo-hi", "min_version": "0.7"},
		{"name": "counttime", "table": "input", "addr": 32, "count": 8, "type": "u32", "words": "lo-hi", "div": 10000, "digits": 2, "min_version": "0.8"}
	]
}
```

Numbers can be written as JSON numbers or as strings, which also allows hex:
`"0x9000"`.

| key | meaning |
| --- | --- |
| `match` | `vendor` and `product`, each a name, `{"regex": "..."}` or a list of them, see below. |
| `include` | Another device file as base: its points come first, and all other keys of this file replace those of the base. A relative name is searched next to the file, then in the device directories; a file never includes itself, so a local `bwct-eth-io88.json` can include the shipped one. Up to 4 levels. |
| `limits.read_registers` | Most registers per read request (default 125, the Modbus limit). Only needed for devices with a lower limit; BWCT devices have none. |
| `limits.read_bits` | Most coils or discrete inputs per read request (default 2000, the Modbus limit). Only needed for devices with a lower limit; BWCT devices have none. |
| `limits.max_gap` | Unused addresses that may be read along to join two reads (default 0). Only for devices whose registers in such gaps are known to be readable without side effects, e.g. because the manufacturer documents them or they have always been read; reading a register can trigger an action, so undefined registers must not be read. BWCT devices reject unused addresses. |
| `limits.write_functions` | Modbus functions the device supports for writing: 5, 6, 15, 16 (default all). BWCT devices use `[5, 6]`. |
| `limits.holes` | Per table, `[first, last]` ranges that are never read, not even across: `{"input": [[10, 11]]}`. |
| `groups` | Named poll groups. `"poll": "once"` reads once after the start; `"poll": 60` reads at most every 60 seconds. Points without a group are read at every poll. |
| `write_blocks` | Holding ranges that the device accepts only as a whole, like the battery setup of the Epever charge controllers: `[{"table": "holding", "start": "0x9000", "count": 15}]`. A write to any point inside one reads the whole block, changes the values and writes it back with function 16. |
| `handler` | Name of a built-in function that runs after the generic part, for things a file cannot express: `ds18b20` (sensors configured per device with `"DS18B20"`), `ds18b20_auto` (sensors found by the device, with the ROM code as key) and `rfid125_key`. If it depends on the device version: a list of objects with `name`, `min_version` and `before_version`, all handlers for the version of the device are run. |

A name in `match` has to be the same as the one of the device. For devices
with many variants use a regular expression (POSIX extended, so `[0-9]` and not
`\d`), which has to match the whole name:

```json
"match": {"vendor": "EPsolar Tech co., Ltd", "product": ["Tracer", {"regex": "Tracer[0-9]+[A-Z]*"}]}
```

A backslash is written twice in JSON: `{"regex": "ABC-1\\.5"}`.

The ETH-IO88P is the ETH-IO88 plus DS18B20 sensors:

```json
{
	"include": "bwct-eth-io88.json",
	"match": {"vendor": "Bernd Walter Computer Technology", "product": ["ETH-IO88P", "ETH-IO88FP"]},
	"handler": [
		{"name": "ds18b20", "before_version": "2.2"},
		{"name": "ds18b20_auto", "min_version": "2.2"}
	]
}
```

From version 2.2 on the device finds the sensors itself, a `"DS18B20"` in the
device config is not needed and ignored. The output has the ROM code of the
sensors as key, written like on the web pages of the device. Sensors that don't
answer are left out:

```json
{"ds18b20": {"5C:00:00:0A:1B:2C:3D:28": {"temperature": 21.5000}}}
```

Older versions still publish an array in the order of the device config.

### Points

| key | meaning |
| --- | --- |
| `name` | Field name in the JSON output and in commands, or a path, see below. |
| `table` | `coil`, `discrete`, `input` or `holding`. |
| `addr` | Address of the first register or bit. |
| `count` | Number of consecutive values; the field is then a JSON array. |
| `array` | `true` gives an array even for `count` 1. |
| `type` | `bool` (default for coil and discrete), `u16` (default for registers), `s16`, `u32`, `s32`, `u64`, `s64`, `f32`. |
| `words` | Word order of multi-register values: `"hi-lo"` (default, first register is the high word) or `"lo-hi"`. |
| `bits` | `[first, last]`: use only these bits of a `u16`/`u32`, as a number. |
| `bit` | Use one bit of a `u16`/`u32`, published as `true`/`false`. |
| `div`, `mul` | Divide or multiply by a factor. The value is published as a decimal number. |
| `scale` | Calculation steps applied in order, for anything more than one factor: `"/4096 *3.3 *11"`. Each step is one of `*`, `/`, `+`, `-` and a number. Commands run the steps backwards. |
| `digits` | Decimal digits of scaled and `f32` values (default 3). |
| `enum` | Maps raw values to texts, numbers or `true`/`false`: `{"0": "idle", "1": "filling"}`. `"default"` is used for raw values without an entry; without it the field is left out (in an array: `null`). |
| `const` | A fixed value instead of `table`/`addr`, e.g. for a flag the device doesn't report. |
| `group` | Poll group, see above. |
| `min_version` | Read only if the device version is at least this, e.g. `"0.10"` (compared as major.minor numbers). |
| `before_version` | Read only if the device version is lower than this. Two points may have the same name if no version has both, e.g. for a register that got a better resolution: one with `"before_version": "2.1"`, the other with `"min_version": "2.1"`. |
| `writable` | The point can be set by command (coil and holding only, no `bits`). |
| `writeonly` | Like `writable`, but the point is never read or published, for devices that can't read back a value. |
| `min`, `max` | Allowed range for commands, in published units. |

Floats that are NaN or infinite are published as `null`.

### Names and paths

A plain name is a field of the output. A list builds nested output: strings
are object keys and numbers are array positions. The RS485-SHTC3 publishes
`{"SHTC3": [{"temperature": 21.5, "humidity": 40.2}]}` with:

```json
{"name": ["SHTC3", 0, "temperature"], "table": "input", "addr": 0, "type": "s16", "div": 10, "digits": 1},
{"name": ["SHTC3", 0, "humidity"], "table": "input", "addr": 1, "div": 10, "digits": 1}
```

If a path ends with a position and the point has a `count`, the values fill
the array from that position on. Several points can fill one array. The
Ethernet-MB TPR with LDR has four 16-bit and four 32-bit counters:

```json
{"name": ["counters", 0], "table": "input", "addr": 0, "count": 4},
{"name": ["counters", 4], "table": "input", "addr": 6, "count": 4, "type": "u32", "words": "lo-hi"}
```

The same way an array can collect registers that are not consecutive, like
the inputs of the MB ADC DAC at registers 2, 1, 8 and 7. Points that would
write to the same position are an error. Only points with a plain name can be
writable.

## Commands

A command (a message to `<maintopic>/cmd`, or stdin of mb_tcpclient
`device_write`) is a JSON object with point names as keys:

```json
{"output": [true, null, false]}
{"pwm_value": [512, 1024]}
{"position": -12.5}
```

- Scaled values are converted back and rounded. Enum points take their
  values (texts etc.); a number is taken as the raw value.
- Integers must be integral and inside the type's range, and inside
  `min`/`max` if given.
- In arrays, `null` keeps the current value.
- Unknown or read-only keys are ignored by mb_mqttbridge; mb_tcpclient
  rejects the command then and writes nothing.
- A command with an invalid value is dropped as a whole (mb_mqttbridge
  logs it, mb_tcpclient reports an error).
- Writes use the fewest requests that `write_functions` permit. Values that
  need more than one register require function 16.
- After a write, the affected groups are read again in the same poll, so the
  new values are published at once.

## Limits learned at runtime

If the device rejects a combined read with exception 2 (illegal address) or
3 (illegal value), it is logged once and the points of that request are read one by one from then on. A device file with too generous limits still
works, but costs more requests, so the log message is a hint to set the right
values in `limits`.

## Saved device data

What doesn't change is read only once and can be saved: the identification
(vendor, product, version), the values of groups with `"poll": "once"` and
the points learned to be read one by one. mb_mqttbridge keeps them while it
runs. mb_tcpclient saves them per device in
`$XDG_CACHE_HOME/bwctmb/<host>_<port>_<address>.json` (default
`~/.cache/bwctmb`), so the next call needs no identification requests. The
values are only used with the same device file. After a device has been
exchanged, `-r` reads everything again.
