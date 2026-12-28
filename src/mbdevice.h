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
 * Modbus devices described by JSON device files: reading all values with as
 * few requests as the device allows, commands as JSON, identification and
 * the data that doesn't change, which can be kept in a cache file.
 * The file format is described in devices/README.md.
 */

#ifndef _BWCTMB_DEVICE
#define _BWCTMB_DEVICE

#include "bwctmb.h"
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

namespace bwct
{

	enum class DevTable { coil, discrete, input, holding };

	// one step of the output path: an object key or an array index
	struct DevPathSeg {
		bool is_index = false;
		int64_t index = 0;
		String key;
	};

	// device versions that have a point or need a handler
	struct DevVersions {
		bool has_min_version = false;
		uint32_t min_major = 0;
		uint32_t min_minor = 0;
		bool has_before_version = false;	// first version without it
		uint32_t before_major = 0;
		uint32_t before_minor = 0;

		bool in_version(uint32_t major, uint32_t minor) const;
	};

	struct DevPoint : DevVersions {
		enum class Type { boolean, u16, s16, u32, s32, u64, s64, f32 };

		String name;			// for messages and commands
		std::vector<DevPathSeg> path;	// position in the output
		DevTable table = DevTable::holding;
		uint16_t addr = 0;
		int count = 1;			// elements
		bool array = false;		// JSON array, also for count == 1
		Type type = Type::u16;
		int words = 1;			// registers per element
		bool lo_first = false;		// word order of multi register values
		int bit_lo = -1;		// optional bit field inside the raw value
		int bit_hi = -1;
		bool as_bool = false;		// single bit published as true/false
		// value = raw with the steps applied in order, from div, mul or scale
		std::vector<std::pair<char, double>> scale_ops;
		int digits = -1;		// decimals, -1: integer output
		std::map<int64_t, JSON> enums;
		bool has_enum_default = false;
		JSON enum_default;
		bool is_const = false;		// fixed value, nothing is read
		JSON const_value;
		bool writeonly = false;		// written by command, never read
		std::string group;
		bool writable = false;
		bool has_min = false;
		bool has_max = false;
		double min = 0;
		double max = 0;

		// number of addresses used by the point
		int span() const {
			return count * words;
		}
		bool is_bit() const {
			return table == DevTable::coil || table == DevTable::discrete;
		}
		bool scaled() const {
			return !scale_ops.empty() || type == Type::f32;
		}
		// read and published
		bool readable() const {
			return !is_const && !writeonly;
		}
		// key of the point in saved data
		String key() const;
	};

	struct DevWriteBlock {
		DevTable table = DevTable::holding;
		uint16_t start = 0;
		int count = 0;
	};

	struct DevHandlerRef : DevVersions {
		String name;
	};

	struct DevGroup {
		bool once = false;		// read only once
		double interval = 0;		// seconds, 0: every poll
	};

	// a vendor or product name of a device file
	struct DevMatch {
		String text;
		bool regex = false;		// text is a regular expression for the whole name

		bool matches(const String& name) const;
		bool operator==(const DevMatch& other) const {
			return regex == other.regex && text == other.text;
		}
	};

	struct DeviceDesc {
		String filename;
		std::vector<DevMatch> vendors;
		std::vector<DevMatch> products;
		// limits of the device
		int read_registers = 125;
		int read_bits = 2000;
		int max_gap = 0;
		std::set<int> write_functions = { 5, 6, 15, 16 };
		std::map<DevTable, std::vector<std::pair<int, int>>> holes;
		std::map<std::string, DevGroup> groups;
		std::vector<DevPoint> points;
		std::vector<DevWriteBlock> write_blocks;
		std::vector<DevHandlerRef> handlers;	// optional additional handler functions

		// 0: no match, 1: with a regular expression, 2: vendor and product by name
		int match_level(const DevMatch& vendor, const DevMatch& product) const;
		bool matches(const String& vendor, const String& product) const;
	};

	// runtime state of one device
	struct DevState {
		// monotonic time of the last read of a group
		std::map<std::string, double> group_read;
		// points that can't be read together with others, learned from
		// "illegal data address/value" answers to combined reads
		std::set<size_t> standalone;
		// last value of each point, points without an entry are not published
		std::map<size_t, JSON> values;
	};

	// a function for what a device file can't describe, named with
	// "handler"; it adds its values to out, dev_cfg is the device config
	typedef void (*DevHandler)(Modbus& mb, uint8_t address, const JSON& dev_cfg, JSON& out);
	// "ds18b20" and "rfid125_key" are built in
	void devhandler_register(const String& name, DevHandler func);

	// the shipped device files and the local ones, which replace or extend them
	std::vector<String> devicefiles_default_dirs();
	// loads all *.json files of the directories, a missing directory is no
	// error; a file in a later directory replaces one with the same name in an
	// earlier directory and wins over earlier files matching the same device,
	// the directories are also searched for relative includes; without a call
	// the default directories are loaded with the first devicefile_find()
	void devicefiles_load_dirs(const std::vector<String>& dirs);
	// parses and checks one device file, throws Error with the reason
	std::shared_ptr<const DeviceDesc> devicefile_load(const String& path);
	// the device file for vendor/product or nullptr
	std::shared_ptr<const DeviceDesc> devicefile_find(const String& vendor, const String& product);

	// a device at an address of a Modbus
	class ModbusDevice {
	private:
		bool have_vendor = false;
		bool have_product = false;
		bool have_version = false;
		bool desc_done = false;
		JSON pending;			// restored data for the device file

		bool available(const DevVersions& p) const;
		void apply_pending();

	public:
		uint8_t address;
		// device config: "vendor", "product", "version" and "device_file"
		// instead of asking the device, and options of the handler
		JSON config;
		String label;			// for log messages
		String vendor;
		String product;
		String version;
		bool legacy_identification = false;	// MEI type 0x0d answered
		std::shared_ptr<const DeviceDesc> desc;
		DevState state;

		ModbusDevice(uint8_t naddress, const JSON& nconfig = JSON(), const String& nlabel = "");

		// vendor, product and version from the config, saved data or the
		// device, and its device file; an interrupted identification is
		// continued with the next call; true if there is a device file
		bool identify(Modbus& mb);
		bool identified() const {
			return have_vendor && have_product && have_version;
		}
		// executes a command {"name": value, ...}, throws Error if it is
		// invalid, nothing is written then
		// names that are unknown, not writable or not available for this
		// device version are skipped
		void command(Modbus& mb, const JSON& cmd);
		// the names in cmd that command() would skip
		std::vector<String> unwritable(const JSON& cmd) const;
		// reads the values that are due and adds all known values to out
		void poll(Modbus& mb, JSON& out);
		// what doesn't change: identification, values of "once" groups and
		// learned limits
		JSON save() const;
		// before identify(), the config wins over saved data
		void restore(const JSON& data);
	};

	// saved device data in a directory, one file per device
	class DeviceCache {
	private:
		String dir;
		String path(const String& host, const String& port, uint8_t address) const;

	public:
		// $XDG_CACHE_HOME/bwctmb or ~/.cache/bwctmb, empty if neither is set
		static String default_dir();
		explicit DeviceCache(String ndir = default_dir()) : dir(std::move(ndir)) {
		}
		bool enabled() const {
			return !dir.empty();
		}
		// false if there is no usable saved data
		bool load(const String& host, const String& port, ModbusDevice& dev) const;
		void save(const String& host, const String& port, const ModbusDevice& dev) const;
		// forget the saved data, e.g. after a firmware update
		void remove(const String& host, const String& port, uint8_t address) const;
	};

}

#endif /* _BWCTMB_DEVICE */
