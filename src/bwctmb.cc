/*
 * Copyright (c) 2001 - 2005 Bernd Walter Computer Technology
 * http://www.bwct.de
 * All rights reserved.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met:
 * 1. Redistributions of source code must retain the above copyright
 *    notice, this list of conditions and the following disclaimer.
 * 2. Redistributions in binary form must reproduce the above copyright
 *    notice, this list of conditions and the following disclaimer in the
 *    documentation and/or other materials provided with the distribution.
 * 3. Neither the name of the author nor the names of its contributors
 *    may be used to endorse or promote products derived from this software
 *    without specific prior written permission
 *
 * THIS SOFTWARE IS PROVIDED BY THE AUTHOR ``AS IS'' AND ANY EXPRESS OR
 * IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED WARRANTIES
 * OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE DISCLAIMED.
 * IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR ANY DIRECT, INDIRECT,
 * INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT
 * NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE,
 * DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY
 * THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
 * (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF
 * THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
 *
 */

// TODO: add interleaving support
// broadcast (address 0) needs no special handling: on Modbus/TCP the TCP device
// (or the bridge) always answers, behind a Modbus/RTU bridge the RTU devices stay
// silent, but the bridge answers as well

#include "bwctmb.h"

namespace bwct
{
	// Modbus function codes as typed constants instead of macros,
	// not every function is implemented (yet)
	static constexpr uint8_t READ_COILS = 0x01;
	static constexpr uint8_t READ_DISCRETE_INPUTS = 0x02;
	static constexpr uint8_t READ_HOLDING_REGISTERS = 0x03;
	static constexpr uint8_t READ_INPUT_REGISTERS = 0x04;
	static constexpr uint8_t WRITE_SINGLE_COIL = 0x05;
	static constexpr uint8_t WRITE_SINGLE_REGISTER = 0x06;
	[[maybe_unused]] static constexpr uint8_t READ_EXCEPTION_STATUS = 0x07;
	[[maybe_unused]] static constexpr uint8_t DIAGNOSTICS = 0x08;
	[[maybe_unused]] static constexpr uint8_t GET_COMM_EVENT_COUNTER = 0x0b;
	[[maybe_unused]] static constexpr uint8_t GET_COMM_EVENT_LOG = 0x0c;
	static constexpr uint8_t WRITE_MULTIPLE_COILS = 0x0f;
	static constexpr uint8_t WRITE_MULTIPLE_REGISTERS = 0x10;
	[[maybe_unused]] static constexpr uint8_t REPORT_SLAVE_ID = 0x11;
	[[maybe_unused]] static constexpr uint8_t READ_FILE_RECORD = 0x14;
	[[maybe_unused]] static constexpr uint8_t WRITE_FILE_RECORD = 0x15;
	static constexpr uint8_t MASK_WRITE_REGISTER = 0x16;
	static constexpr uint8_t READ_WRITE_MULTIPLE_REGISTERS = 0x17;
	[[maybe_unused]] static constexpr uint8_t READ_FIFO_QUEUE = 0x18;
	static constexpr uint8_t ENCAPSULATED_INTERFACE_TRANSPORT = 0x2b;
	// MEI type of Read Device Identification as the Modbus specification defines it
	static constexpr uint8_t READ_DEVICE_IDENTIFICATION = 0x0e;
	// older BWCT devices (and this library before) use 0x0d, which the
	// specification assigns to CANopen General Reference, see *_legacy()
	static constexpr uint8_t READ_DEVICE_IDENTIFICATION_LEGACY = 0x0d;
	static constexpr uint8_t VENDOR_SET_ADDRESS = 0x41;
	static constexpr uint8_t VENDOR_READ_MAGCARD = 0x42;
	static constexpr uint8_t VENDOR_PAGEDATA = 0x43;
	static constexpr uint8_t VENDOR_WRITE_PAGE = 0x44;
	static constexpr uint8_t VENDOR_RESET = 0x45;
	// combined PAGEDATA + WRITE_PAGE with 32 bit address, only sent to
	// devices which announce it in their VENDOR_BOOTLOADER response
	static constexpr uint8_t VENDOR_PAGEDATA_WRITE = 0x46;
	static constexpr uint8_t VENDOR_BOOTLOADER = 0x49;
	// largest block for VENDOR_PAGEDATA_WRITE: unit + function + 4 byte
	// address + data must fit into the 8 bit length of the MBAP header
	static constexpr size_t FW_MAX_BLOCK = 240;

	void
	Modbus::do_packet() {
		uint8_t header[6];
		uint8_t spacket[300];
		uint8_t address = packet[0];
		uint8_t function = packet[1];
		ssize_t res;
		int ntry;

		sequence++;

		ntry = 0;
		header[0] = sequence >> 8; // transaction identifier
		header[1] = sequence & 0xff;
		header[2] = 0x00; // protocol identifier
		header[3] = 0x00;
		header[4] = 0x00;
		header[5] = packetlen;

		bcopy(header, &spacket[0], sizeof(header));
		bcopy(packet, &spacket[sizeof(header)], packetlen);
		// packetlen is overwritten by the response, a retry must resend the original length
		const ssize_t spacketlen = sizeof(header) + packetlen;

		for (;;) {
			try {
				// (re)connect inside the try, so a failed connect is retried as well
				if (!bus || !bus->opened()) {
					reconnect();
				}
				res = bus->write(spacket, spacketlen);
				if (res != spacketlen)
					throw Error(String("TCP write failure"), 0, address, IP, Port);

				res = bus->read(header, sizeof(header));
				if (res != sizeof(header))
					throw Error(String("TCP read failure"), 0, address, IP, Port);

				packetlen = header[5];
				// a length > 255 does not fit into packet[]
				// unit identifier and function code are at least 2 bytes
				if (packetlen < 2 || header[4] != 0)
					throw Error(String("Invalid response"), 0, address, IP, Port);
				res = bus->read(packet, packetlen);
				if (res != packetlen)
					throw Error(String("TCP read failure"), 0, address, IP, Port);

				if (!ignore_sequence) {
					if (header[0] != (sequence >> 8) ||
					    header[1] != (sequence & 0xff)) {
						throw Error(String("different sequence in response"), 0, address, IP, Port);
					}
				}
				// the response must belong to this request (matters with ignore_sequence)
				if ((packet[1] & 0x7f) != function) {
					throw Error(String("unexpected function code in response"), 0, address, IP, Port);
				}
				break;
			} catch (...) {
				// drop the connection: a late response would otherwise be read
				// as the answer to the next request, the next try reconnects
				bus.reset();
				if (ntry >= retries) {
					throw;
				}
				ntry++;
				usleep(100);
			}
		}
		if ((packet[1] & 0x80) && packetlen < 3) {
			throw Error(String("Invalid response"), 0, address, IP, Port);
		}
		if (packet[1] & 0x80) {
			switch (packet[2]) {
			case 0x01:
				throw Error(String("illegal function"), packet[2], address, IP, Port);
			case 0x02:
				throw Error(String("illegal data address"), packet[2], address, IP, Port);
			case 0x03:
				throw Error(String("illegal data value"), packet[2], address, IP, Port);
			case 0x04:
				throw Error(String("slave device failure"), packet[2], address, IP, Port);
			case 0x05:
				throw Error(String("acknowledge"), packet[2], address, IP, Port);
			case 0x06:
				throw Error(String("slave device busy"), packet[2], address, IP, Port);
			case 0x08:
				throw Error(String("memory parity error"), packet[2], address, IP, Port);
			case 0x0a:
				throw Error(String("gateway path unavailable"), packet[2], address, IP, Port);
			case 0x0b:
				throw Error(String("gateway target device failed to respond"), packet[2], address, IP, Port);
			default:
				throw Error(String("unknown error ") + packet[2], packet[2], address, IP, Port);
			}
		}
		return;

	}

	void
	Modbus::reconnect() {
		bus.reset(new Network::Net());
		// set the timeout first, connect_tcp() uses it as connect timeout
		bus->settimeout(timeout);
		bus->connect_tcp(IP, Port);
		bus->nodelay(1);
	}

	// Modbus limits the quantity of a request, a larger one does not fit into
	// one response (and is rejected by the device anyway)
	void
	Modbus::check_quantity(uint8_t address, const char* func, int count, int max) {
		if (count < 1 || count > max) {
			throw Error(S + func + ": invalid quantity " + count + ", allowed is 1.." + max, 0, address, IP, Port);
		}
	}

	// a read response is: address, function, byte count, data
	// many devices answer with additional bytes (and a byte count covering them
	// or not), that is accepted, only a response missing data is rejected
	void
	Modbus::check_read_response(uint8_t address, int bytecount) {
		if (packetlen < 3 + bytecount || packet[2] < bytecount) {
			throw Error(S + "wrong response size: " + (int)packetlen + " bytes with byte count " +
			    (int)((packetlen >= 3) ? packet[2] : 0) + ", expected at least " + (3 + bytecount) +
			    " bytes with byte count " + bytecount, 0, address, IP, Port);
		}
	}

	// write responses have a fixed size, additional bytes are accepted
	void
	Modbus::check_response_length(uint8_t address, int len) {
		if (packetlen < len) {
			throw Error(S + "wrong response size: " + (int)packetlen + " bytes, expected at least " + len,
			    0, address, IP, Port);
		}
	}

	bool
	Modbus::read_discrete_input(uint8_t address, uint16_t num) {
		bool ret;

		Mutex::Guard mutex(mtx_bus);
		packet[0] = address;
		packet[1] = READ_DISCRETE_INPUTS;
		packet[2] = num >> 8;
		packet[3] = num & 0xff;
		packet[4] = 0x00;
		packet[5] = 0x01;
		packetlen = 6;
		do_packet();
		check_read_response(address, (1 + 7) / 8);
		ret = packet[3];
		mutex.unlock();

		return ret;
	}

	SArray<bool>
	Modbus::read_discrete_inputs(uint8_t address, uint16_t num, uint16_t count) {
		SArray<bool> ret;
		int i;

		check_quantity(address, "read_discrete_inputs", count, 2000);
		Mutex::Guard mutex(mtx_bus);
		packet[0] = address;
		packet[1] = READ_DISCRETE_INPUTS;
		packet[2] = num >> 8;
		packet[3] = num & 0xff;
		packet[4] = count >> 8;
		packet[5] = count & 0xff;
		packetlen = 6;
		do_packet();
		check_read_response(address, (count + 7) / 8);
		for (i = 0; i < count; i++) {
			if (packet[3 + i / 8] & (1 << (i & 0x07)))
				ret[i] = 1;
			else
				ret[i] = 0;
		}
		mutex.unlock();

		return ret;
	}

	bool
	Modbus::read_coil(uint8_t address, uint16_t num) {
		bool ret;

		Mutex::Guard mutex(mtx_bus);
		packet[0] = address;
		packet[1] = READ_COILS;
		packet[2] = num >> 8;
		packet[3] = num & 0xff;
		packet[4] = 0x00;
		packet[5] = 0x01;
		packetlen = 6;
		do_packet();
		check_read_response(address, (1 + 7) / 8);
		ret = packet[3];
		mutex.unlock();

		return ret;
	}

	SArray<bool>
	Modbus::read_coils(uint8_t address, uint16_t num, uint16_t count) {
		SArray<bool> ret;
		int i;

		check_quantity(address, "read_coils", count, 2000);
		Mutex::Guard mutex(mtx_bus);
		packet[0] = address;
		packet[1] = READ_COILS;
		packet[2] = num >> 8;
		packet[3] = num & 0xff;
		packet[4] = count >> 8;
		packet[5] = count & 0xff;
		packetlen = 6;
		do_packet();
		check_read_response(address, (count + 7) / 8);
		for (i = 0; i < count; i++) {
			if (packet[3 + i / 8] & (1 << (i & 0x07)))
				ret[i] = 1;
			else
				ret[i] = 0;
		}
		mutex.unlock();

		return ret;
	}

	void
	Modbus::write_coil(uint8_t address, uint16_t num, bool val) {
		Mutex::Guard mutex(mtx_bus);
		packet[0] = address;
		packet[1] = WRITE_SINGLE_COIL;
		packet[2] = num >> 8;
		packet[3] = num & 0xff;
		packet[4] = (val) ? 0xff : 0x00;
		packet[5] = 0x00;
		packetlen = 6;
		do_packet();
		check_response_length(address, 6);
		mutex.unlock();
	}

	void
	Modbus::write_coils(uint8_t address, uint16_t num, SArray<bool> val) {
		uint16_t i;

		// Modbus limit: 1..1968 coils per request (also keeps packet[] in bounds)
		if (val.max < 0 || val.max + 1 > 1968) {
			throw Error(S + "write_coils: invalid number of coils " + (val.max + 1), 0, address, IP, Port);
		}
		Mutex::Guard mutex(mtx_bus);
		packet[0] = address;
		packet[1] = WRITE_MULTIPLE_COILS;
		packet[2] = num >> 8;
		packet[3] = num & 0xff;
		packet[4] = (val.max + 1) >> 8;
		packet[5] = (val.max + 1) & 0xff;
		packet[6] = (val.max + 8) / 8;
		for (i = 0; i <= val.max; i++) {
			if ((i & 0x7) == 0)
				packet[7 + i / 8] = 0;
			if (val[i])
				packet[7 + i / 8] |= 1 << (i & 0x7);
		}
		packetlen = 7 + (val.max + 8) / 8;
		do_packet();
		check_response_length(address, 6);
		mutex.unlock();
	}

	uint16_t
	Modbus::read_input_register(uint8_t address, uint16_t num) {
		uint16_t ret;

		Mutex::Guard mutex(mtx_bus);
		packet[0] = address;
		packet[1] = READ_INPUT_REGISTERS;
		packet[2] = num >> 8;
		packet[3] = num & 0xff;
		packet[4] = 0x00;
		packet[5] = 0x01;
		packetlen = 6;
		do_packet();
		check_read_response(address, 1 * 2);
		ret = (uint16_t)packet[3] << 8 | packet[4];
		mutex.unlock();

		return ret;
	}

	SArray<uint16_t>
	Modbus::read_input_registers(uint8_t address, uint16_t num, uint16_t count) {
		SArray<uint16_t> ret;
		int i;

		check_quantity(address, "read_input_registers", count, 125);
		Mutex::Guard mutex(mtx_bus);
		packet[0] = address;
		packet[1] = READ_INPUT_REGISTERS;
		packet[2] = num >> 8;
		packet[3] = num & 0xff;
		packet[4] = count >> 8;
		packet[5] = count & 0xff;
		packetlen = 6;
		do_packet();
		check_read_response(address, count * 2);
		for (i = 0; i < count; i++) {
			ret[i] = (uint16_t)packet[3 + 2 * i] << 8 | packet[4 + 2 * i];
		}
		mutex.unlock();

		return ret;
	}

	uint16_t
	Modbus::read_holding_register(uint8_t address, uint16_t num) {
		uint16_t ret;

		Mutex::Guard mutex(mtx_bus);
		packet[0] = address;
		packet[1] = READ_HOLDING_REGISTERS;
		packet[2] = num >> 8;
		packet[3] = num & 0xff;
		packet[4] = 0x00;
		packet[5] = 0x01;
		packetlen = 6;
		do_packet();
		check_read_response(address, 1 * 2);
		ret = (uint16_t)packet[3] << 8 | packet[4];
		mutex.unlock();

		return ret;
	}

	SArray<uint16_t>
	Modbus::read_holding_registers(uint8_t address, uint16_t num, uint16_t count) {
		SArray<uint16_t> ret;
		int i;

		check_quantity(address, "read_holding_registers", count, 125);
		Mutex::Guard mutex(mtx_bus);
		packet[0] = address;
		packet[1] = READ_HOLDING_REGISTERS;
		packet[2] = num >> 8;
		packet[3] = num & 0xff;
		packet[4] = count >> 8;
		packet[5] = count & 0xff;
		packetlen = 6;
		do_packet();
		check_read_response(address, count * 2);
		for (i = 0; i < count; i++) {
			ret[i] = (uint16_t)packet[3 + 2 * i] << 8 | packet[4 + 2 * i];
		}
		mutex.unlock();

		return ret;
	}

	void
	Modbus::write_register(uint8_t address, uint16_t num, uint16_t val) {
		Mutex::Guard mutex(mtx_bus);
		packet[0] = address;
		packet[1] = WRITE_SINGLE_REGISTER;
		packet[2] = num >> 8;
		packet[3] = num & 0xff;
		packet[4] = val >> 8;
		packet[5] = val & 0xff;
		packetlen = 6;
		do_packet();
		check_response_length(address, 6);
		mutex.unlock();
	}

	void
	Modbus::write_registers(uint8_t address, uint16_t num, SArray<uint16_t> val) {
		int i;

		// Modbus limit: 1..123 registers per request (also keeps packet[] in bounds)
		if (val.max < 0 || val.max + 1 > 123) {
			throw Error(S + "write_registers: invalid number of registers " + (val.max + 1), 0, address, IP, Port);
		}
		Mutex::Guard mutex(mtx_bus);
		packet[0] = address;
		packet[1] = WRITE_MULTIPLE_REGISTERS;
		packet[2] = num >> 8;
		packet[3] = num & 0xff;
		packet[4] = (val.max + 1) >> 8;
		packet[5] = (val.max + 1) & 0xff;
		packet[6] = (val.max + 1) * 2;
		for (i = 0; i <= val.max; i++) {
			packet[7 + 2 * i] = val[i] >> 8;
			packet[8 + 2 * i] = val[i] & 0xff;
		}
		packetlen = 7 + 2 * (val.max + 1);
		do_packet();
		check_response_length(address, 6);
		mutex.unlock();
	}

	SArray<uint16_t>
	Modbus::read_write_registers(uint8_t address, uint16_t rnum, uint16_t count, uint16_t wnum, SArray<uint16_t> val) {
		SArray<uint16_t> ret;
		int i;

		// Modbus limit: 1..121 write registers per request (also keeps packet[] in bounds)
		if (val.max < 0 || val.max + 1 > 121) {
			throw Error(S + "read_write_registers: invalid number of registers " + (val.max + 1), 0, address, IP, Port);
		}
		check_quantity(address, "read_write_registers", count, 125);
		Mutex::Guard mutex(mtx_bus);
		packet[0] = address;
		packet[1] = READ_WRITE_MULTIPLE_REGISTERS;
		packet[2] = rnum >> 8;
		packet[3] = rnum & 0xff;
		packet[4] = count >> 8;
		packet[5] = count & 0xff;
		packet[6] = wnum >> 8;
		packet[7] = wnum & 0xff;
		// write quantity, then write byte count, then the values
		packet[8] = (val.max + 1) >> 8;
		packet[9] = (val.max + 1) & 0xff;
		packet[10] = (val.max + 1) * 2;
		for (i = 0; i <= val.max; i++) {
			packet[11 + 2 * i] = val[i] >> 8;
			packet[12 + 2 * i] = val[i] & 0xff;
		}
		packetlen = 11 + 2 * (val.max + 1);
		do_packet();
		check_read_response(address, count * 2);
		for (i = 0; i < count; i++) {
			ret[i] = (uint16_t)packet[3 + 2 * i] << 8 | packet[4 + 2 * i];
		}
		mutex.unlock();

		return ret;
		// TODO: fall back to split read/write
	}

	// Read Device Identification (0x2B/0x0E)
	// one request: individual access (code 4) for the object num
	// or a stream access (codes 1 to 3) from object id num on
	// returns the more follows flag and the next object id for stream access
	bool
	Modbus::identification_request(uint8_t address, uint8_t mei, uint8_t code, uint8_t num, AArray<String, uint8_t>& objects, uint8_t& next) {
		packet[0] = address;
		packet[1] = ENCAPSULATED_INTERFACE_TRANSPORT;
		packet[2] = mei;
		packet[3] = code;
		packet[4] = num;
		packetlen = 5;
		do_packet();
		// address, function, MEI type, code, conformity level, more follows,
		// next object id, number of objects, then id, length and value per object
		if (packetlen < 8 || packet[2] != mei || packet[3] != code) {
			throw Error(S + "wrong device identification response, " + (int)packetlen + " bytes", 0, address, IP, Port);
		}
		const int numobjects = packet[7];
		int pos = 8;
		for (int o = 0; o < numobjects; o++) {
			// the object length comes from the device, check it against the received data
			if (pos + 2 > packetlen || pos + 2 + packet[pos + 1] > packetlen) {
				throw Error(S + "wrong response size in device identification object " + o, 0, address, IP, Port);
			}
			const uint8_t id = packet[pos];
			const int len = packet[pos + 1];
			String value;
			for (int x = 0; x < len; x++) {
				// a String is NUL terminated, devices may pad their values with NUL
				if (packet[pos + 2 + x] != 0) {
					value.push_back((char)packet[pos + 2 + x]);
				}
			}
			objects[id] = value;
			pos += 2 + len;
		}
		// additional bytes after the last object are ignored
		next = packet[6];
		return (packet[5] == 0xff);
	}

	String
	Modbus::identification(uint8_t address, uint8_t num) {
		return identification_object(address, READ_DEVICE_IDENTIFICATION, num);
	}

	String
	Modbus::identification_legacy(uint8_t address, uint8_t num) {
		return identification_object(address, READ_DEVICE_IDENTIFICATION_LEGACY, num);
	}

	String
	Modbus::identification_auto(uint8_t address, uint8_t num, bool& legacy) {
		int firstcode = 0;
		for (int attempt = 0; attempt < 2; attempt++) {
			const bool leg = (attempt == 0) ? legacy : !legacy;
			try {
				String ret = leg ? identification_legacy(address, num) : identification(address, num);
				legacy = leg;
				return ret;
			} catch (Error& e) {
				if (e.get_errno() == 0) {
					// no exception response (timeout, broken answer)
					throw;
				}
				if (attempt == 0) {
					firstcode = e.get_errno();
				} else {
					throw Error(S + "device identification of object " + (int)num + " refused, exception " +
					    firstcode + " with MEI type " + (leg ? "0x0e" : "0x0d") + ", " + (int)e.get_errno() +
					    " with " + (leg ? "0x0d" : "0x0e"), e.get_errno(), address, IP, Port);
				}
			}
		}
		throw Error("device identification: not reached", 0, address, IP, Port);
	}

	AArray<String, uint8_t>
	Modbus::identification_stream(uint8_t address, uint8_t category) {
		return identification_objects(address, READ_DEVICE_IDENTIFICATION, category);
	}

	AArray<String, uint8_t>
	Modbus::identification_stream_legacy(uint8_t address, uint8_t category) {
		return identification_objects(address, READ_DEVICE_IDENTIFICATION_LEGACY, category);
	}

	String
	Modbus::identification_object(uint8_t address, uint8_t mei, uint8_t num) {
		AArray<String, uint8_t> objects;
		uint8_t next;
		Mutex::Guard mutex(mtx_bus);
		identification_request(address, mei, 4, num, objects, next);
		mutex.unlock();
		if (!objects.contains(num)) {
			throw Error(S + "device identification object " + (int)num + " missing in response", 0, address, IP, Port);
		}
		return objects[num];
	}

	AArray<String, uint8_t>
	Modbus::identification_objects(uint8_t address, uint8_t mei, uint8_t category) {
		// 1: basic (0x00-0x02), 2: regular (up to 0x7f), 3: extended (up to 0xff)
		if (category < 1 || category > 3) {
			throw Error(S + "identification_stream: invalid category " + (int)category + ", allowed is 1..3", 0, address, IP, Port);
		}
		AArray<String, uint8_t> objects;
		uint8_t num = 0;
		Mutex::Guard mutex(mtx_bus);
		// a response may not hold all objects, the device then sets more follows
		// and names the object id to continue with, the loop is bounded in case
		// a broken device keeps on asking for more
		for (int request = 0; request < 256; request++) {
			uint8_t next;
			const int before = objects.size();
			if (!identification_request(address, mei, category, num, objects, next)) {
				mutex.unlock();
				return objects;
			}
			if (objects.size() == before) {
				throw Error(S + "device identification: more follows without new objects", 0, address, IP, Port);
			}
			num = next;
		}
		throw Error(S + "device identification: too many follow-up requests", 0, address, IP, Port);
	}

	void
	Modbus::mask_write_register(uint8_t address, uint16_t num, uint16_t andval, uint16_t orval) {
		Mutex::Guard mutex(mtx_bus);
		packet[0] = address;
		packet[1] = MASK_WRITE_REGISTER;
		packet[2] = num >> 8;
		packet[3] = num & 0xff;
		packet[4] = andval >> 8;
		packet[5] = andval & 0xff;
		packet[6] = orval >> 8;
		packet[7] = orval & 0xff;
		packetlen = 8;
		do_packet();
		check_response_length(address, 8);
		// TODO: fall back to read-modify-write
		mutex.unlock();
	}

	void
	Modbus::bwct_set_address(uint8_t address, uint8_t naddress, const String& serial) {
		Mutex::Guard mutex(mtx_bus);
		packet[0] = address;
		packet[1] = VENDOR_SET_ADDRESS;
		packet[2] = naddress;
		if (serial.length() < 10)
			throw Error(String("Serial has wrong length"), 0, address, IP, Port);
		bcopy(serial.c_str(), &packet[3], 10);
		packetlen = 13;
		do_packet();
		mutex.unlock();
	}

	String
	Modbus::bwct_read_magcard(uint8_t address) {
		String ret;
		int i;
		uint16_t numbits;

		Mutex::Guard mutex(mtx_bus);
		packet[0] = address;
		packet[1] = VENDOR_READ_MAGCARD;
		packetlen = 2;
		do_packet();
		if (packetlen < 4) {
			throw Error(String("wrong response size"), 0, address, IP, Port);
		}
		numbits = packet[2] << 8 | packet[3];
		// the bit count comes from the device, check it against the received data
		if (4 + (numbits + 7) / 8 > packetlen) {
			throw Error(String("wrong response size"), 0, address, IP, Port);
		}
		for (i = 0; i < numbits; i++) {
			if (packet[4 + (i / 8)] &
			    (0x80 >> (i & 7))) {
				ret += "0";
			} else {
				ret += "1";
			}
		}
		mutex.unlock();

		return ret;
	}

	void
	Modbus::bwct_fw_update(uint8_t address, const String& fwpath) {
		File firmware;
		ssize_t pagesize;
		uint32_t fwaddress = 0;
		uint8_t pagedata[FW_MAX_BLOCK];
		// classic BWCT bootloader: 64 byte pages, PAGEDATA + WRITE_PAGE
		size_t blocksize = 64;
		bool combined = false;

		firmware.open(fwpath);
		int page_retries = 0;
		int retries_sum = 0;

		Mutex::Guard mutex(mtx_bus);
		try {
			packet[0] = address;
			packet[1] = VENDOR_BOOTLOADER;
			packetlen = 2;
			do_packet();
			// Newer devices answer with their capabilities:
			//   'B' 'W' <protocol version> <max block, 16 bit>
			// Older devices answer without data, with an exception or
			// not at all (reboot into the bootloader) - they keep the
			// classic 64 byte pages.
			if (packetlen >= 7 && packet[2] == 'B' && packet[3] == 'W' &&
			    packet[4] >= 1) {
				size_t maxblock = static_cast<size_t>(packet[5]) << 8 | packet[6];
				if (maxblock > sizeof(pagedata)) {
					maxblock = sizeof(pagedata);
				}
				maxblock &= ~static_cast<size_t>(3);
				if (maxblock >= 64) {
					blocksize = maxblock;
					combined = true;
					printf("device supports combined pages of %zu bytes\n", blocksize);
				}
			}
		} catch (std::exception& e) {
			fprintf(stderr, "Error: %s - ignoring\n", e.what());
		}

		// pad a short last page with 0xff (erased flash), not with the previous page
		memset(pagedata, 0xff, sizeof(pagedata));
		while ((pagesize = firmware.read(pagedata, blocksize)) > 0) {
			bool written = 0;
			page_retries = 0;
			do {
				try {
					if (combined) {
						// one request per block, 32 bit address: a
						// retry of an already written block is
						// acknowledged by the device without writing
						packet[0] = address;
						packet[1] = VENDOR_PAGEDATA_WRITE;
						packet[2] = fwaddress >> 24;
						packet[3] = (fwaddress >> 16) & 0xff;
						packet[4] = (fwaddress >> 8) & 0xff;
						packet[5] = fwaddress & 0xff;
						bcopy(pagedata, &packet[6], blocksize);
						packetlen = 6 + blocksize;
						if (page_retries == 0) {
							printf("sending page %u\n", static_cast<unsigned>(fwaddress));
						} else {
							printf("sending page %u retry %i\n", static_cast<unsigned>(fwaddress), page_retries);
						}
						do_packet();
					} else {
						// classic protocol: 16 bit address (wraps like before)
						uint16_t addr16 = fwaddress & 0xffff;
						packet[0] = address;
						packet[1] = VENDOR_PAGEDATA;
						packet[2] = addr16 >> 8;
						packet[3] = addr16 & 0xff;
						packetlen = 4;
						// always a full page, a short last page is padded in pagedata
						bcopy(pagedata, &packet[4], blocksize);
						packetlen += blocksize;
						if (page_retries == 0) {
							printf("sending pagedata %i\n", addr16);
						} else {
							printf("sending pagedata %i retry %i\n", addr16, page_retries);
						}
						do_packet();

						packet[0] = address;
						packet[1] = VENDOR_WRITE_PAGE;
						packetlen = 2;
						printf("writing pagedata %i\n", addr16);
						do_packet();
					}

					fwaddress += blocksize;
					written = true;
					memset(pagedata, 0xff, sizeof(pagedata));
				} catch (...) {
					page_retries++;
					retries_sum++;
					if (page_retries > 4) {
						throw;
					}
				}
			} while (!written);
		};

		packet[0] = address;
		packet[1] = VENDOR_RESET;
		packetlen = 2;
		do_packet();

		printf("retries %i\n", retries_sum);
		mutex.unlock();
	}

}

