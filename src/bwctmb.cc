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

#include <exception>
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
	static constexpr uint8_t DIAGNOSTICS = 0x08;
	[[maybe_unused]] static constexpr uint8_t GET_COMM_EVENT_COUNTER = 0x0b;
	[[maybe_unused]] static constexpr uint8_t GET_COMM_EVENT_LOG = 0x0c;
	static constexpr uint8_t WRITE_MULTIPLE_COILS = 0x0f;
	static constexpr uint8_t WRITE_MULTIPLE_REGISTERS = 0x10;
	[[maybe_unused]] static constexpr uint8_t REPORT_SLAVE_ID = 0x11;
	static constexpr uint8_t READ_FILE_RECORD = 0x14;
	static constexpr uint8_t WRITE_FILE_RECORD = 0x15;
	// the only reference type of the file record functions
	static constexpr uint8_t FILE_REFERENCE_TYPE = 0x06;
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

	// the device answered an identification request, but not as expected
	class IdentificationError : public Modbus::Error {
	public:
		using Modbus::Error::Error;
	};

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
			throw IdentificationError(S + "wrong device identification response, " + (int)packetlen + " bytes", 0, address, IP, Port);
		}
		const int numobjects = packet[7];
		int pos = 8;
		for (int o = 0; o < numobjects; o++) {
			// the object length comes from the device, check it against the received data
			if (pos + 2 > packetlen || pos + 2 + packet[pos + 1] > packetlen) {
				throw IdentificationError(S + "wrong response size in device identification object " + o, 0, address, IP, Port);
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
		// The access to single objects is optional, some devices only support
		// reading all objects of a category
		auto stream = [&](bool leg, String& ret) {
			const uint8_t category = (num <= 0x02) ? 1 : (num <= 0x7f) ? 2 : 3;
			try {
				AArray<String, uint8_t> objects = leg ?
				    identification_stream_legacy(address, category) : identification_stream(address, category);
				if (!objects.contains(num)) {
					return false;
				}
				ret = objects[num];
				legacy = leg;
				return true;
			} catch (std::exception&) {
				// the caller reports the answer to the single access
				return false;
			}
		};

		String ret;
		int codes[2] = { 0, 0 };
		std::exception_ptr invalid;
		for (int attempt = 0; attempt < 2; attempt++) {
			const bool leg = (attempt == 0) ? legacy : !legacy;
			try {
				ret = leg ? identification_legacy(address, num) : identification(address, num);
				legacy = leg;
				return ret;
			} catch (IdentificationError&) {
				// Epever charge controllers answer with an incomplete response
				if (stream(leg, ret)) {
					return ret;
				}
				if (!invalid) {
					invalid = std::current_exception();
				}
			} catch (Error& e) {
				codes[attempt] = e.get_errno();
				// no answer of the device: broken connection or an exception
				// of the gateway, another request would not help
				const bool noanswer = codes[attempt] == 0 || codes[attempt] == 0x0a || codes[attempt] == 0x0b;
				if (noanswer && !invalid) {
					throw;
				}
			} catch (std::exception&) {
				if (!invalid) {
					throw;
				}
			}
		}
		if (invalid) {
			std::rethrow_exception(invalid);
		}
		const bool first = legacy;
		if (stream(false, ret)) {
			return ret;
		}
		throw Error(S + "device identification of object " + (int)num + " refused, exception " +
		    codes[0] + " with MEI type " + (first ? "0x0d" : "0x0e") + ", " + codes[1] +
		    " with " + (first ? "0x0e" : "0x0d"), codes[1], address, IP, Port);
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
			throw IdentificationError(S + "device identification object " + (int)num + " missing in response", 0, address, IP, Port);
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

	SArray<uint16_t>
	Modbus::read_file_record(uint8_t address, uint16_t file, uint16_t record, uint16_t count) {
		SArray<uint16_t> ret;
		int i;

		// Modbus limit: the response data length is at most 0xf5
		check_quantity(address, "read_file_record", count, 121);
		Mutex::Guard mutex(mtx_bus);
		packet[0] = address;
		packet[1] = READ_FILE_RECORD;
		packet[2] = 7; // byte count, one sub-request
		packet[3] = FILE_REFERENCE_TYPE;
		packet[4] = file >> 8;
		packet[5] = file & 0xff;
		packet[6] = record >> 8;
		packet[7] = record & 0xff;
		packet[8] = count >> 8;
		packet[9] = count & 0xff;
		packetlen = 10;
		do_packet();
		// data length, then for the sub-request: length, reference type, values
		check_read_response(address, 2 + count * 2);
		if (packet[3] < 1 + count * 2 || packet[4] != FILE_REFERENCE_TYPE) {
			throw Error(S + "read_file_record: wrong sub-response with length " + (int)packet[3] +
			    " and reference type " + (int)packet[4], 0, address, IP, Port);
		}
		for (i = 0; i < count; i++) {
			ret[i] = (uint16_t)packet[5 + 2 * i] << 8 | packet[6 + 2 * i];
		}
		mutex.unlock();

		return ret;
	}

	void
	Modbus::write_file_record(uint8_t address, uint16_t file, uint16_t record, SArray<uint16_t> val) {
		int i;

		// Modbus limit: the request data length is at most 0xfb (also keeps packet[] in bounds)
		check_quantity(address, "write_file_record", val.max + 1, 122);
		const uint16_t count = val.max + 1;
		Mutex::Guard mutex(mtx_bus);
		packet[0] = address;
		packet[1] = WRITE_FILE_RECORD;
		packet[2] = 7 + 2 * count; // byte count, one sub-request
		packet[3] = FILE_REFERENCE_TYPE;
		packet[4] = file >> 8;
		packet[5] = file & 0xff;
		packet[6] = record >> 8;
		packet[7] = record & 0xff;
		packet[8] = count >> 8;
		packet[9] = count & 0xff;
		for (i = 0; i < count; i++) {
			packet[10 + 2 * i] = val[i] >> 8;
			packet[11 + 2 * i] = val[i] & 0xff;
		}
		packetlen = 10 + 2 * count;
		do_packet();
		// the response is an echo of the request
		check_response_length(address, 10 + 2 * count);
		mutex.unlock();
	}

	uint16_t
	Modbus::diagnostics(uint8_t address, uint16_t subfunction, uint16_t data) {
		Mutex::Guard mutex(mtx_bus);
		packet[0] = address;
		packet[1] = DIAGNOSTICS;
		packet[2] = subfunction >> 8;
		packet[3] = subfunction & 0xff;
		packet[4] = data >> 8;
		packet[5] = data & 0xff;
		packetlen = 6;
		do_packet();
		check_response_length(address, 6);
		if (((uint16_t)packet[2] << 8 | packet[3]) != subfunction) {
			throw Error("diagnostics: wrong subfunction in the answer", 0, address, IP, Port);
		}
		return (uint16_t)packet[4] << 8 | packet[5];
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

	// Firmware update over holding registers with MCUboot, 32 bit values with the
	// high word first:
	//   0xF000 CTRL      write: command, read: state
	//   0xF001 ERROR     last error, write 0 to clear
	//   0xF002 SIZE      size of the image
	//   0xF004 CRC       CRC-32 of the image
	//   0xF006 WRITTEN   accepted bytes
	//   0xF008 SLOTSIZE  size of the update slot
	//   0xF00A MAXBLOCK  data bytes per block
	//   0xF00B CONFIRMED running firmware is confirmed
	//   0xF00C VERSION   major, minor, revision, build (32 bit)
	//   0xF011 SWAPTYPE  not used here
	//   0xF100 DATA      offset (32 bit) and data, only with function 0x10
	static constexpr uint16_t MBDFU_CTRL = 0xf000;
	static constexpr uint16_t MBDFU_ERROR = 0xf001;
	static constexpr uint16_t MBDFU_DATA = 0xf100;
	static constexpr uint16_t MBDFU_NUM_STATUS = 0x12;

	static constexpr uint16_t MBDFU_CMD_START = 1;
	static constexpr uint16_t MBDFU_CMD_FINISH_TEST = 2;
	static constexpr uint16_t MBDFU_CMD_ABORT = 4;
	static constexpr uint16_t MBDFU_CMD_CONFIRM = 5;
	static constexpr uint16_t MBDFU_CMD_REBOOT = 6;

	// function 0x10 takes up to 123 registers, two of them are the offset
	static constexpr size_t MBDFU_MAX_BLOCK = (123 - 2) * 2;
	// checking the whole image in the flash takes longer than usual requests
	static constexpr uint16_t MBDFU_TIMEOUT = 10000;
	static constexpr int MBDFU_RETRIES = 4;
	// seconds until the reboot command is sent again, if the device still waits
	static constexpr int MBDFU_REBOOT_REPEAT = 5;

	static constexpr uint32_t MCUBOOT_MAGIC = 0x96f3b83d;
	static constexpr size_t MCUBOOT_HEADER_SIZE = 32;

	// CRC-32 as zlib's crc32(), libbwct may be built without zlib
	static uint32_t
	mbdfu_crc32(const std::vector<uint8_t>& data) {
		uint32_t crc = 0xffffffff;
		for (uint8_t c : data) {
			crc ^= c;
			for (int i = 0; i < 8; i++) {
				crc = (crc >> 1) ^ ((crc & 1) ? 0xedb88320 : 0);
			}
		}
		return ~crc;
	}

	static String
	mbdfu_version(unsigned major, unsigned minor, unsigned revision, uint32_t build) {
		return S + (int64_t)major + "." + (int64_t)minor + "." + (int64_t)revision + "+" + (int64_t)build;
	}

	// exception codes worth another try: device busy or, behind a gateway,
	// not answering in time
	static bool
	mbdfu_transient(uint8_t code) {
		return code == 0x05 || code == 0x06 || code == 0x0a || code == 0x0b;
	}

	// restores timeout and retries, a changed timeout needs a new connection
	class Modbus::SettingsGuard {
	private:
		Modbus& mb;
		const uint16_t timeout;
		const uint8_t retries;
	public:
		SettingsGuard(Modbus& nmb) : mb(nmb), timeout(nmb.timeout), retries(nmb.retries) {
		}
		SettingsGuard(const SettingsGuard&) = delete;
		SettingsGuard& operator=(const SettingsGuard&) = delete;
		~SettingsGuard() {
			set(timeout, retries);
		}
		void set(uint16_t ntimeout, uint8_t nretries) {
			mb.timeout = ntimeout;
			mb.retries = nretries;
			mb.bus.reset();
		}
	};

	String
	Modbus::MbdfuStatus::state_text() const {
		switch (state) {
		case IDLE:
			return "idle";
		case RECEIVING:
			return "receiving";
		case READY:
			return "update requested";
		}
		return S + "unknown state " + (int)state;
	}

	String
	Modbus::MbdfuStatus::error_text() const {
		switch (error) {
		case 0:
			return "none";
		case 1:
			return "invalid size";
		case 2:
			return "flash access failed";
		case 3:
			return "wrong offset";
		case 4:
			return "incomplete";
		case 5:
			return "wrong CRC";
		case 6:
			return "no MCUboot image";
		case 7:
			return "MCUboot request failed";
		case 8:
			return "denied";
		case 9:
			return "wrong state";
		}
		return S + "unknown error " + (int)error;
	}

	Modbus::MbdfuStatus
	Modbus::mbdfu_read_status(uint8_t address) {
		packet[0] = address;
		packet[1] = READ_HOLDING_REGISTERS;
		packet[2] = MBDFU_CTRL >> 8;
		packet[3] = MBDFU_CTRL & 0xff;
		packet[4] = 0x00;
		packet[5] = MBDFU_NUM_STATUS;
		packetlen = 6;
		do_packet();
		check_read_response(address, MBDFU_NUM_STATUS * 2);

		auto reg = [&](int i) -> uint16_t {
			return (uint16_t)packet[3 + 2 * i] << 8 | packet[4 + 2 * i];
		};
		auto reg32 = [&](int i) -> uint32_t {
			return (uint32_t)reg(i) << 16 | reg(i + 1);
		};
		MbdfuStatus ret;
		ret.state = reg(0);
		ret.error = reg(1);
		ret.written = reg32(6);
		ret.slotsize = reg32(8);
		ret.maxblock = reg(10);
		ret.confirmed = reg(11) != 0;
		ret.version = mbdfu_version(reg(12), reg(13), reg(14), reg32(15));
		return ret;
	}

	// write registers, data is sent as it is; the device acknowledges a repeated
	// data block, so every write used here can be repeated, except for the
	// reboot command (repeat = false)
	void
	Modbus::mbdfu_write(uint8_t address, uint16_t num, const uint8_t* data, size_t len, bool repeat) {
		for (int ntry = 0;; ntry++) {
			try {
				packet[0] = address;
				packet[1] = WRITE_MULTIPLE_REGISTERS;
				packet[2] = num >> 8;
				packet[3] = num & 0xff;
				packet[4] = 0x00;
				packet[5] = len / 2;
				packet[6] = len;
				bcopy(data, &packet[7], len);
				packetlen = 7 + len;
				do_packet();
				check_response_length(address, 6);
				return;
			} catch (Error& e) {
				if (!repeat || !mbdfu_transient(e.get_errno()) || ntry >= MBDFU_RETRIES) {
					throw;
				}
			}
			usleep(500000);
		}
	}

	void
	Modbus::mbdfu_command(uint8_t address, uint16_t cmd, bool repeat) {
		const uint8_t data[2] = { (uint8_t)(cmd >> 8), (uint8_t)(cmd & 0xff) };
		mbdfu_write(address, MBDFU_CTRL, data, sizeof(data), repeat);
	}

	// The device reads the image back from the flash and answers afterwards. If
	// the answer got lost a repeated command is refused, the state then tells
	// whether the first one was successful.
	void
	Modbus::mbdfu_finish(uint8_t address) {
		for (int ntry = 0;; ntry++) {
			String msg;
			try {
				mbdfu_command(address, MBDFU_CMD_FINISH_TEST);
				return;
			} catch (std::exception& e) {
				msg = e.what();
			}
			const MbdfuStatus st = mbdfu_read_status(address);
			if (st.state == MbdfuStatus::READY) {
				return;
			}
			if (st.state != MbdfuStatus::RECEIVING || st.error != 0 || ntry >= MBDFU_RETRIES) {
				throw Error(S + "firmware update: image refused: " + st.error_text() + " (" + msg + ")",
				    0, address, IP, Port);
			}
			usleep(500000);
		}
	}

	Modbus::MbdfuStatus
	Modbus::mbdfu_status(uint8_t address) {
		Mutex::Guard mutex(mtx_bus);
		return mbdfu_read_status(address);
	}

	void
	Modbus::mbdfu_confirm(uint8_t address) {
		Mutex::Guard mutex(mtx_bus);
		mbdfu_command(address, MBDFU_CMD_CONFIRM);
		if (!mbdfu_read_status(address).confirmed) {
			throw Error("firmware update: firmware is still not confirmed", 0, address, IP, Port);
		}
	}

	Modbus::MbdfuStatus
	Modbus::mbdfu_update(uint8_t address, const String& fwpath, bool confirm,
	    const mbdfu_progress_t& progress, int reboot_timeout) {
		// read and check the file before the device is touched
		std::vector<uint8_t> image;
		{
			File firmware;
			uint8_t buf[4096];
			ssize_t res;

			firmware.open(fwpath);
			while ((res = firmware.read(buf, sizeof(buf))) > 0) {
				image.insert(image.end(), buf, buf + res);
			}
			if (res < 0) {
				throw Error(S + "firmware update: reading " + fwpath + " failed", 0, address, IP, Port);
			}
		}
		// the header is little endian
		auto le = [&](size_t pos, int bytes) -> uint32_t {
			uint32_t val = 0;
			for (int i = bytes - 1; i >= 0; i--) {
				val = val << 8 | image[pos + i];
			}
			return val;
		};
		if (image.size() < MCUBOOT_HEADER_SIZE || le(0, 4) != MCUBOOT_MAGIC) {
			throw Error(S + "firmware update: " + fwpath + " is not a signed MCUboot image", 0, address, IP, Port);
		}
		const String version = mbdfu_version(image[20], image[21], le(22, 2), le(24, 4));
		const uint32_t crc = mbdfu_crc32(image);
		const uint32_t size = image.size();

		Mutex::Guard mutex(mtx_bus);
		SettingsGuard settings(*this);
		settings.set(std::max(timeout, MBDFU_TIMEOUT), retries);

		MbdfuStatus st;
		try {
			st = mbdfu_read_status(address);
		} catch (Error& e) {
			if (e.get_errno() == 0x01 || e.get_errno() == 0x02) {
				throw Error("firmware update: not supported by the device (no update registers)",
				    e.get_errno(), address, IP, Port);
			}
			throw;
		}
		const String old_version = st.version;
		if (size > st.slotsize) {
			throw Error(S + "firmware update: image has " + (int64_t)size + " bytes, the device takes up to " +
			    (int64_t)st.slotsize, 0, address, IP, Port);
		}
		// whole registers
		const size_t blocksize = std::min<size_t>(st.maxblock, MBDFU_MAX_BLOCK) & ~static_cast<size_t>(1);
		if (blocksize == 0) {
			throw Error("firmware update: invalid block size of the device", 0, address, IP, Port);
		}

		// the error of the device says more than the Modbus exception
		auto device_error = [&](const String& what, Error& e) -> Error {
			String reason;
			try {
				const MbdfuStatus est = mbdfu_read_status(address);
				if (est.error != 0) {
					reason = S + ": " + est.error_text();
				}
			} catch (...) {
			}
			return Error(S + "firmware update: " + what + reason + " (" + e.what() + ")", e.get_errno(),
			    address, IP, Port);
		};

		try {
			// ends an interrupted transfer
			mbdfu_command(address, MBDFU_CMD_ABORT);
			const uint8_t regs[] = {
				0, 0,	// clear the error
				(uint8_t)(size >> 24), (uint8_t)(size >> 16), (uint8_t)(size >> 8), (uint8_t)size,
				(uint8_t)(crc >> 24), (uint8_t)(crc >> 16), (uint8_t)(crc >> 8), (uint8_t)crc
			};
			mbdfu_write(address, MBDFU_ERROR, regs, sizeof(regs));
			mbdfu_command(address, MBDFU_CMD_START);
		} catch (Error& e) {
			throw device_error("start failed", e);
		}

		for (size_t offset = 0; offset < size;) {
			uint8_t data[4 + MBDFU_MAX_BLOCK];
			const size_t len = std::min<size_t>(blocksize, size - offset);
			size_t datalen = 4 + len;

			data[0] = (offset >> 24) & 0xff;
			data[1] = (offset >> 16) & 0xff;
			data[2] = (offset >> 8) & 0xff;
			data[3] = offset & 0xff;
			bcopy(&image[offset], &data[4], len);
			if (len & 1) {
				// only whole registers, the device knows the size
				data[datalen++] = 0xff;
			}
			try {
				mbdfu_write(address, MBDFU_DATA, data, datalen);
			} catch (Error& e) {
				throw device_error(S + "writing at " + (int64_t)offset + " failed", e);
			}
			offset += len;
			if (progress) {
				progress(offset, size);
			}
		}

		mbdfu_finish(address);

		// One short try at a time from here on. The new firmware is on a test
		// run after the reboot, another reboot would revert it. So the command
		// must not be repeated just because its answer got lost.
		settings.set(3000, 0);
		auto reboot = [&]() {
			try {
				mbdfu_command(address, MBDFU_CMD_REBOOT, false);
			} catch (Error& e) {
				if (e.get_errno() != 0 && !mbdfu_transient(e.get_errno())) {
					throw device_error("reboot refused", e);
				}
			} catch (std::exception&) {
				// no connection, the state tells what happened
			}
		};
		reboot();

		// The device still answers for a moment before it reboots, the state is
		// only reset by the reboot.
		const time_t end = time(NULL) + reboot_timeout;
		time_t repeat = time(NULL) + MBDFU_REBOOT_REPEAT;
		for (;;) {
			sleep(1);
			bool waiting = false;
			try {
				st = mbdfu_read_status(address);
				if (st.state != MbdfuStatus::READY) {
					break;
				}
				waiting = true;
			} catch (std::exception&) {
				// not up again yet
			}
			if (waiting && time(NULL) >= repeat) {
				// the command did not arrive
				reboot();
				repeat = time(NULL) + MBDFU_REBOOT_REPEAT;
			}
			if (time(NULL) >= end) {
				throw Error(S + "firmware update: device did not come back within " + reboot_timeout +
				    " seconds after the reboot", 0, address, IP, Port);
			}
		}
		settings.set(MBDFU_TIMEOUT, 2);

		// MCUboot starts the old firmware again if it does not accept the image,
		// a new one is not confirmed yet
		if (st.version != version || (version == old_version && st.confirmed)) {
			throw Error(S + "firmware update: device still runs version " + st.version +
			    ", image is " + version + " (image rejected by MCUboot, wrong signature?)",
			    0, address, IP, Port);
		}
		if (confirm && !st.confirmed) {
			mbdfu_command(address, MBDFU_CMD_CONFIRM);
			st = mbdfu_read_status(address);
			if (!st.confirmed) {
				throw Error("firmware update: new firmware runs, but could not be confirmed",
				    0, address, IP, Port);
			}
		}
		return st;
	}

}
