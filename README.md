# libbwctmb

libbwctmb is a C++ library for [Modbus](https://modbus.org)/TCP client support.
For non TCP devices it is expected to run a bridge device or software, like the [BWCT](https://www.bwct.de/) DIN-ETH-IO88 device for RS485 Modbus/RTU.

## Installation

[libbwct](https://github.com/ticso24/libbwct) is required

```sh
cmake .
make
make install
```

## Device files

`bwctmb/mbdevice.h` reads and writes complete devices described by JSON device
files, shared by mb_mqttbridge, mb_tcpclient and other programs:

  * `ModbusDevice`: identification (from the config, saved data or the
    device), `poll()` reads the due values into a JSON object, `command()`
    writes a JSON object
  * `DeviceCache`: saves the fixed data of a device (identification, values
    read once) as JSON file, so that short-lived programs don't read it again
  * the device files are installed in `share/bwctmb/devices`, own files go to
    `etc/bwctmb/devices`; see [devices/README.md](devices/README.md)

```c++
bwct::Modbus mb("192.168.1.10", "502");
bwct::ModbusDevice dev(3);
if (dev.identify(mb)) {
	bwct::JSON values;
	dev.poll(mb, values);
}
```

## Firmware update

  * `Modbus::bwct_fw_update()`: BWCT bootloader protocol with vendor function
    codes
  * `Modbus::mbdfu_update()`: over holding registers. Takes the signed image
    (`firmware.signed.bin`), the device checks size and CRC, The bootloader the
    signature. The new firmware is confirmed when it answers with the expected
    version, otherwise the next reboot reverts to the old one.
    `mbdfu_status()` and `mbdfu_confirm()` are the single steps.

Both are BWCT specific protocols, Modbus itself has no standard for firmware
updates. Devices of other vendors don't support them.

### mbdfu registers

Holding registers, read with function 0x03 and written with function 0x10.
32 bit values have the high word first. The range 0xF000 to 0xF1FF is reserved
for the update; it doesn't collide with register 0xFFFF, which BWCT RS485
devices use to set their Modbus address.

| Register | Name | Access | Meaning |
|---|---|---|---|
| 0xF000 | CTRL | R/W | write: command, read: state |
| 0xF001 | ERROR | R/W | last error, 0 is none, write 0 to clear |
| 0xF002 | SIZE | R/W | size of the image in bytes (32 bit) |
| 0xF004 | CRC | R/W | CRC-32 of the image, as zlib's crc32() (32 bit) |
| 0xF006 | WRITTEN | R | accepted bytes (32 bit) |
| 0xF008 | SLOTSIZE | R | size of the update slot (32 bit) |
| 0xF00A | MAXBLOCK | R | data bytes per block, up to 242 |
| 0xF00B | CONFIRMED | R | 1: confirmed, 0: test run |
| 0xF00C | VERSION | R | major, minor, revision, build (32 bit) |
| 0xF011 | SWAPTYPE | R | Bootloader swap type |
| 0xF100 | DATA | W | offset (32 bit), followed by the data |

  * commands: 1 start, 2 check and request a test update, 3 check and request a
    permanent update, 4 abort, 5 confirm the running firmware, 6 reboot
  * states: 0 idle, 1 receiving, 2 update requested
  * errors: 1 size, 2 flash access, 3 offset, 4 incomplete, 5 CRC,
    6 no Bootloader image, 7 Bootloader request, 8 denied, 9 wrong state

An update writes SIZE and CRC, then command 1, all data blocks in ascending
order, command 2 and command 6. The new firmware is confirmed with command 5.
A block that was already accepted has to be acknowledged without writing it
again, the client repeats a block when the answer got lost. Command 6 must not
be repeated that way: the new firmware is on a test run after the reboot, another
reboot reverts it. It is only sent again while the state still is 2.

## Source Code

The source code is available under
  * GitHub: <https://github.com/ticso24/libbwctmb>

## License
BSD

