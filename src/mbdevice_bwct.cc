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

/*
 * Handlers for the parts of BWCT devices that a device file can't describe,
 * device files name them with "handler".
 */

#include "mbdevice.h"
#include <algorithm>
#include <cmath>

namespace bwct
{

	namespace {

		// DS18B20 sensors at the input registers given in the device config
		// with "DS18B20": [{"register": 5}, ...]
		void ds18b20(Modbus& mb, uint8_t address, const JSON& dev_cfg, JSON& out)
		{
			if (!dev_cfg.contains("DS18B20")) {
				return;
			}
			Array<JSON> sensors;
			int64_t max_sensor = dev_cfg["DS18B20"].get_array().max;
			for (int64_t i = 0; i <= max_sensor; i++) {
				uint16_t sensor_register = dev_cfg["DS18B20"][i]["register"].get_numstr().getll();
				try {
					int16_t value = mb.read_input_register(address, sensor_register);
					double temp = (double)value / 16;
					AArray<JSON> sensor;
					String s;
					s.printf("%.*lf", 4, temp);
					JSON t;
					t.set_number(s);
					sensor["temperature"] = t;
					sensors[i] = sensor;
				} catch (...) {
				}
			}
			out["ds18b20"] = sensors;
		}

		// DS18B20 sensors that the device found itself, with the ROM code
		// as key: {"ds18b20": {"5C:00:00:0A:1B:2C:3D:28": {"temperature": 21.5}}}
		// 0xF300: number of entries
		// 0xF310: entries with 4 registers ROM code, valid flag, 1/16 degree C
		void ds18b20_auto(Modbus& mb, uint8_t address, const JSON& /* dev_cfg */, JSON& out)
		{
			const int entry_size = 6;
			const int max_entries = 120 / entry_size;	// per request
			AArray<JSON> sensors;
			int count = mb.read_input_register(address, 0xf300);
			for (int first = 0; first < count; first += max_entries) {
				int num = std::min(count - first, max_entries);
				auto regs = mb.read_input_registers(address, 0xf310 + first * entry_size, num * entry_size);
				for (int i = 0; i < num; i++) {
					int pos = i * entry_size;
					if (regs[pos + 4] == 0) {
						// doesn't answer
						continue;
					}
					String rom;
					rom.printf("%02X:%02X:%02X:%02X:%02X:%02X:%02X:%02X",
					    regs[pos] >> 8, regs[pos] & 0xff,
					    regs[pos + 1] >> 8, regs[pos + 1] & 0xff,
					    regs[pos + 2] >> 8, regs[pos + 2] & 0xff,
					    regs[pos + 3] >> 8, regs[pos + 3] & 0xff);
					String s;
					s.printf("%.*lf", 4, (double)(int16_t)regs[pos + 5] / 16);
					JSON t;
					t.set_number(s);
					AArray<JSON> sensor;
					sensor["temperature"] = t;
					sensors[rom] = sensor;
				}
			}
			out["ds18b20"] = sensors;
		}

		// the key of the 125kHz RFID readers as a hex string of variable length
		void rfid125_key(Modbus& mb, uint8_t address, const JSON& /* dev_cfg */, JSON& out)
		{
			auto int_inputs = mb.read_input_registers(address, 0, 11);
			if (int_inputs[0] != 0) {
				String key;
				String tmp;
				uint8_t nibble;
				int len = (int_inputs[0] > 10) ? 10 : int_inputs[0];
				for (int i = 1; i <= len; i++) {
					nibble = (int_inputs[i] >> 4) & 0x0f;
					tmp.printf("%c", (nibble > 9) ? 'a' - 10 + nibble : '0' + nibble);
					key += tmp;
					nibble = int_inputs[i] & 0x0f;
					tmp.printf("%c", (nibble > 9) ? 'a' - 10 + nibble : '0' + nibble);
					key += tmp;
					if (i < len) {
						key += ":";
					}
				}
				out["key"] = key;
			}
		}

	}

	std::map<std::string, DevHandler>
	devhandlers_builtin()
	{
		return {
			{ "ds18b20", ds18b20 },
			{ "ds18b20_auto", ds18b20_auto },
			{ "rfid125_key", rfid125_key },
		};
	}

}
