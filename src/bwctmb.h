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

#ifndef _BWCTMB
#define _BWCTMB

#include <bwct/bwct.h>
#include <functional>

namespace bwct
{

	class Modbus : public Base {
	private:
		uint8_t packet[256];
		uint8_t packetlen;
		uint8_t retries;
		uint16_t sequence;
		String IP;
		String Port;
		std::unique_ptr<Network::Net> bus;
		Mutex mtx_bus;
		bool ignore_sequence;
		uint16_t timeout;

		class SettingsGuard;

		void do_packet();
		void reconnect();
		void check_quantity(uint8_t address, const char* func, int count, int max);
		void check_read_response(uint8_t address, int bytecount);
		void check_response_length(uint8_t address, int len);
		bool identification_request(uint8_t address, uint8_t mei, uint8_t code, uint8_t num, AArray<String, uint8_t>& objects, uint8_t& next);
		String identification_object(uint8_t address, uint8_t mei, uint8_t num);
		AArray<String, uint8_t> identification_objects(uint8_t address, uint8_t mei, uint8_t category);

	public:
		// state of the register based firmware update, see mbdfu_update()
		class MbdfuStatus {
		public:
			enum State {
				IDLE = 0,
				RECEIVING = 1,
				// update requested, waits for the reboot
				READY = 2
			};
			uint16_t state;
			uint16_t error;
			uint32_t written;
			uint32_t slotsize;
			uint16_t maxblock;
			// false: test run, the next reboot reverts to the old firmware
			bool confirmed;
			// running firmware: major.minor.revision+build
			String version;

			String state_text() const;
			String error_text() const;
		};
		// sent and total bytes
		typedef std::function<void(size_t, size_t)> mbdfu_progress_t;

		class Error : public bwct::Error {
		public:
			uint8_t mb_error;
			uint8_t address;
			String IP;
			String Port;
			Error(const String& nmsg, uint8_t nmb_error, uint8_t naddress, const String& nIP, const String& nPort, const String& nrequest = "")
			    : bwct::Error("", false) {
				mb_error = nmb_error;
				address = naddress;
				IP = nIP;
				Port = nPort;
				String fill;
				if (!nrequest.empty()) {
					fill = " ";
				}
				msg = S + "MB " + naddress + "@[" + nIP + "]:" + nPort + ": " + nrequest + fill + nmsg;

				// the base class would log the still empty message
				syslog(LOG_INFO, "Error thrown: %s", msg.c_str());
			}
			Error(const char* nmsg, uint8_t nmb_error, uint8_t naddress, const String& nIP, const String& nPort, const String& nrequest = "")
			    : bwct::Error("", false) {
				mb_error = nmb_error;
				address = naddress;
				IP = nIP;
				Port = nPort;
				String fill;
				if (!nrequest.empty()) {
					fill = " ";
				}
				msg = S + "MB " + naddress + "@[" + nIP + "]:" + nPort + ": " + nrequest + fill + nmsg;

				// the base class would log the still empty message
				syslog(LOG_INFO, "Error thrown: %s", msg.c_str());
			}
			uint8_t get_errno() {
				return mb_error;
			}
		};

		Modbus(const String& nIP, const String& nPort) {
			IP = nIP;
			Port = nPort;
			retries = 4;
			sequence = getrandom();
			ignore_sequence = false;
			timeout = 2000;
		}

		void set_retries(int new_retries) {
			retries = new_retries;
		}
		void set_ignore_sequence(bool new_ignore_sequence) {
			ignore_sequence = new_ignore_sequence;
		}
		void set_timeout(uint16_t new_timeout) {
			timeout = new_timeout;
		}
		bool read_discrete_input(uint8_t address, uint16_t num);
		SArray<bool> read_discrete_inputs(uint8_t address, uint16_t num, uint16_t count);
		bool read_coil(uint8_t address, uint16_t num);
		SArray<bool> read_coils(uint8_t address, uint16_t num, uint16_t count);
		void write_coil(uint8_t address, uint16_t num, bool val);
		void write_coils(uint8_t address, uint16_t num, SArray<bool> val);
		uint16_t read_input_register(uint8_t address, uint16_t num);
		SArray<uint16_t> read_input_registers(uint8_t address, uint16_t num, uint16_t count);
		uint16_t read_holding_register(uint8_t address, uint16_t num);
		SArray<uint16_t> read_holding_registers(uint8_t address, uint16_t num, uint16_t count);
		void write_register(uint8_t address, uint16_t num, uint16_t val);
		void write_registers(uint8_t address, uint16_t num, SArray<uint16_t> val);
		// Read Device Identification (0x2B/0x0E) of one object
		// (0: VendorName, 1: ProductCode, 2: MajorMinorRevision, ...)
		String identification(uint8_t address, uint8_t num);
		// all identification objects of a category: 1 basic, 2 regular, 3 extended,
		// keyed by object id
		AArray<String, uint8_t> identification_stream(uint8_t address, uint8_t category = 1);
		// the same with MEI type 0x0d, which older BWCT devices (and this library
		// before) use instead of 0x0e; a device that does not know the requested
		// MEI type answers with a Modbus exception (Error::get_errno() != 0), so
		// try the standard variant first and fall back to the legacy one
		String identification_legacy(uint8_t address, uint8_t num);
		AArray<String, uint8_t> identification_stream_legacy(uint8_t address, uint8_t category = 1);
		// one object with both MEI types: legacy says which one to try first,
		// afterwards the one that answered; the other one is only tried after
		// an exception response of the device, not after a timeout or if the
		// gateway reports a missing device; a device that doesn't support
		// single objects is asked for all objects of the category
		String identification_auto(uint8_t address, uint8_t num, bool& legacy);
		void mask_write_register(uint8_t address, uint16_t num, uint16_t andval, uint16_t orval);
		SArray<uint16_t> read_write_registers(uint8_t address, uint16_t rnum, uint16_t count, uint16_t wnum, SArray<uint16_t> val);
		// file records (functions 0x14 and 0x15): count registers of a file,
		// beginning with a record number; one request can read up to 121 and
		// write up to 122 registers
		SArray<uint16_t> read_file_record(uint8_t address, uint16_t file, uint16_t record, uint16_t count);
		void write_file_record(uint8_t address, uint16_t file, uint16_t record, SArray<uint16_t> val);
		// function 0x08, returns the data field of the answer; for the
		// counters data must be 0
		uint16_t diagnostics(uint8_t address, uint16_t subfunction, uint16_t data = 0);
		void bwct_set_address(uint8_t address, uint8_t naddress, const String& serial);
		String bwct_read_magcard(uint8_t address);
		void bwct_fw_update(uint8_t address, const String& fwpath);
		// Firmware update over holding registers (0xF000 and up) for devices
		// with bootloader. The file is a signed firmware image (firmware.signed.bin).
		// The device checks size and CRC and reboots into the new firmware,
		// which is confirmed when it answers with the expected version. Without
		// confirm it is a test run: the next reboot reverts to the old one
		// (unless the device confirms itself, some do that after a while).
		// reboot_timeout: seconds to wait for the device after the reboot
		// The bus is locked until the update is finished.
		// returns the status after the update
		MbdfuStatus mbdfu_update(uint8_t address, const String& fwpath, bool confirm = true,
		    const mbdfu_progress_t& progress = nullptr, int reboot_timeout = 90);
		MbdfuStatus mbdfu_status(uint8_t address);
		// confirm the running firmware
		void mbdfu_confirm(uint8_t address);

	private:
		// without locking, for mbdfu_*()
		MbdfuStatus mbdfu_read_status(uint8_t address);
		void mbdfu_write(uint8_t address, uint16_t num, const uint8_t* data, size_t len, bool repeat = true);
		void mbdfu_command(uint8_t address, uint16_t cmd, bool repeat = true);
		void mbdfu_finish(uint8_t address);
	};

}

#endif /* _BWCTMB */
