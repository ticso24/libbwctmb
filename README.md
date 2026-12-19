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

## Source Code

The source code is available under
  * GitHub: <https://github.com/ticso24/libbwctmb>

## License
BSD

