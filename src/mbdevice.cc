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

#include "mbdevice.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <dirent.h>
#include <mutex>
#include <sys/stat.h>
#include <syslog.h>
#include <unistd.h>

#ifndef BWCTMB_DEVICE_DIR
#define BWCTMB_DEVICE_DIR "/usr/local/share/bwctmb/devices"
#endif
#ifndef BWCTMB_LOCAL_DEVICE_DIR
#define BWCTMB_LOCAL_DEVICE_DIR "/usr/local/etc/bwctmb/devices"
#endif

namespace bwct
{

	// the built in handlers, in mbdevice_bwct.cc
	std::map<std::string, DevHandler> devhandlers_builtin();

	namespace {

		std::mutex registry_mtx;
		// devices found by vendor/product, with the position of their
		// directory: a later directory wins
		std::vector<std::pair<size_t, std::shared_ptr<const DeviceDesc>>> registry;
		// device directories, also searched for relative includes
		std::vector<String> search_dirs;
		bool dirs_loaded = false;
		// held while directories are loaded
		std::mutex load_mtx;

		std::map<std::string, DevHandler>& handlers()
		{
			static std::map<std::string, DevHandler> h = devhandlers_builtin();
			return h;
		}

		// with registry_mtx held
		bool handler_exists(const String& name)
		{
			return handlers().count(name.c_str()) != 0;
		}

		// a JSON number, null for NaN and Inf, which JSON can not represent
		JSON d_to_json(double val, int digits)
		{
			JSON ret;
			if (std::isfinite(val)) {
				String s;
				s.printf("%.*lf", digits, val);
				ret.set_number(s);
			}
			return ret;
		}
		// all loaded files by path, also those named with "device_file"
		std::map<std::string, std::shared_ptr<const DeviceDesc>> files;

		const char* table_name(DevTable t)
		{
			switch (t) {
			case DevTable::coil:
				return "coil";
			case DevTable::discrete:
				return "discrete";
			case DevTable::input:
				return "input";
			case DevTable::holding:
				return "holding";
			}
			return "?";
		}

		double monotonic_now()
		{
			struct timespec ts;
			clock_gettime(CLOCK_MONOTONIC, &ts);
			return (double)ts.tv_sec + (double)ts.tv_nsec / 1000000000;
		}

		// a JSON number or a string like "0x3000"
		int64_t get_int(const JSON& j, const String& what)
		{
			String s;
			if (j.is_number()) {
				s = j.get_numstr();
			} else if (j.is_string()) {
				s = j.get_str();
			} else {
				throw Error(S + what + ": number expected");
			}
			const char* p = s.c_str();
			char* end;
			errno = 0;
			long long v = strtoll(p, &end, 0);
			if (end == p || *end != '\0' || errno != 0) {
				throw Error(S + what + ": invalid integer \"" + s + "\"");
			}
			return v;
		}

		double get_double(const JSON& j, const String& what)
		{
			if (!j.is_number()) {
				throw Error(S + what + ": number expected");
			}
			return j.get_numstr().getd();
		}

		String get_string(const JSON& j, const String& what)
		{
			if (!j.is_string()) {
				throw Error(S + what + ": string expected");
			}
			return j.get_str();
		}

		DevTable get_table(const JSON& j, const String& what)
		{
			String t = get_string(j, what);
			if (t == "coil") {
				return DevTable::coil;
			} else if (t == "discrete") {
				return DevTable::discrete;
			} else if (t == "input") {
				return DevTable::input;
			} else if (t == "holding") {
				return DevTable::holding;
			}
			throw Error(S + what + ": unknown table \"" + t + "\", use coil, discrete, input or holding");
		}

		// "major.minor" of the device version, missing parts are UINT32_MAX
		void parse_version(const String& version, uint32_t& major, uint32_t& minor)
		{
			major = UINT32_MAX;
			minor = UINT32_MAX;
			Array<String> v = version.split(".");
			if (v.max >= 0) {
				major = v[0].getll();
			}
			if (v.max >= 1) {
				minor = v[1].getll();
			}
		}

		// "min_version" and "before_version" of a point or handler
		void parse_versions(const JSON& j, const String& what, DevVersions& v)
		{
			if (j.contains("min_version")) {
				v.has_min_version = true;
				parse_version(get_string(j["min_version"], what + " min_version"), v.min_major, v.min_minor);
			}
			if (j.contains("before_version")) {
				v.has_before_version = true;
				parse_version(get_string(j["before_version"], what + " before_version"), v.before_major, v.before_minor);
				if (v.has_min_version && !v.in_version(v.min_major, v.min_minor)) {
					throw Error(S + what + ": before_version must be higher than min_version");
				}
			}
		}

		// keys starting with '_' are comments
		void check_keys(const JSON& obj, std::initializer_list<const char*> allowed, const String& what)
		{
			if (!obj.is_object()) {
				throw Error(S + what + ": object expected");
			}
			for (const auto& [key, value] : obj.get_object()) {
				(void)value;
				if (key.starts_with('_')) {
					continue;
				}
				bool ok = false;
				for (const char* a : allowed) {
					if (key == a) {
						ok = true;
						break;
					}
				}
				if (!ok) {
					throw Error(S + what + ": unknown key \"" + key + "\"");
				}
			}
		}

		// a name or {"regex": "..."}, or a list of them
		std::vector<DevMatch> get_matches(const JSON& j, const String& what)
		{
			std::vector<DevMatch> ret;
			auto add = [&](const JSON& e) {
				DevMatch m;
				if (e.is_object()) {
					check_keys(e, { "regex" }, what);
					if (!e.contains("regex")) {
						throw Error(S + what + ": regex missing");
					}
					m.text = get_string(e["regex"], what + " regex");
					m.regex = true;
					if (m.text.empty()) {
						throw Error(S + what + ": empty regex");
					}
					try {
						// alone, a wrong one may be valid with the added brackets
						(void)String().re_comp(m.text);
						(void)m.matches("");
					} catch (std::exception& ex) {
						throw Error(S + what + ": regex \"" + m.text + "\": " + ex.what());
					}
				} else {
					m.text = get_string(e, what);
				}
				ret.push_back(m);
			};
			if (j.is_array()) {
				for (const auto& e : j.get_array()) {
					add(e);
				}
			} else {
				add(j);
			}
			return ret;
		}

		JSON read_json_file(const String& path)
		{
			File f;
			f.open(path, O_RDONLY);
			String content(f);
			JSON json;
			json.parse(content);
			return json;
		}

		// "include" loads another device file as base, "points" are appended,
		// all other keys replace those of the base
		JSON resolve_includes(const String& path, int depth = 0)
		{
			if (depth > 4) {
				throw Error("include nesting too deep");
			}
			JSON json = read_json_file(path);
			if (!json.is_object() || !json.contains("include")) {
				return json;
			}
			String inc = get_string(json["include"], "include");
			if (!inc.starts_with('/')) {
				// next to the file, then in the device directories; never the
				// including file itself, so a local file can extend the
				// shipped file of the same name
				std::vector<String> candidates;
				size_t slash = path.rfind('/');
				candidates.push_back(slash != String::npos ? path.substr(0, slash + 1) + inc : inc);
				for (const auto& dir : search_dirs) {
					candidates.push_back(dir + "/" + inc);
				}
				char* self = realpath(path.c_str(), NULL);
				String found;
				for (const auto& c : candidates) {
					char* real = realpath(c.c_str(), NULL);
					bool ok = real != NULL && (self == NULL || strcmp(real, self) != 0);
					free(real);
					if (ok) {
						found = c;
						break;
					}
				}
				free(self);
				if (found.empty()) {
					throw Error(S + "include " + inc + " not found");
				}
				inc = found;
			}
			JSON base = resolve_includes(inc, depth + 1);
			for (const auto& [key, value] : json.get_object()) {
				if (key == "include") {
					continue;
				}
				if (key == "points" && base.contains("points")) {
					for (const auto& p : value.get_array()) {
						base["points"].get_array().push_back(p);
					}
				} else {
					base[key] = value;
				}
			}
			return base;
		}

		DevPoint parse_point(const JSON& j, const String& what, const DeviceDesc& desc)
		{
			DevPoint p;
			if (!j.is_object() || !j.contains("name")) {
				throw Error(S + what + ": name missing");
			}
			// a name is an object key or a path like ["status", "Power-On"] or
			// ["measurements", 0, "O2 [%]"] with array indexes as numbers
			const JSON& nj = j["name"];
			if (nj.is_array()) {
				const auto& arr = nj.get_array();
				if (arr.size() == 0) {
					throw Error(S + what + ": empty name");
				}
				for (const auto& e : arr) {
					DevPathSeg seg;
					if (e.is_number()) {
						seg.is_index = true;
						seg.index = get_int(e, what + " name");
						if (seg.index < 0 || seg.index > 1999) {
							throw Error(S + what + ": invalid index in name");
						}
						p.name += S + "[" + seg.index + "]";
					} else {
						seg.key = get_string(e, what + " name");
						if (!p.name.empty()) {
							p.name += ".";
						}
						p.name += seg.key;
					}
					p.path.push_back(seg);
				}
				if (p.path[0].is_index) {
					throw Error(S + what + ": a name must start with a key");
				}
			} else {
				DevPathSeg seg;
				seg.key = get_string(nj, what + " name");
				p.name = seg.key;
				p.path.push_back(seg);
			}
			String pw = S + "point \"" + p.name + "\"";
			if (j.contains("const")) {
				check_keys(j, { "name", "const", "group", "min_version", "before_version" }, pw);
				p.is_const = true;
				p.const_value = j["const"];
			} else {
				check_keys(j, { "name", "table", "addr", "count", "array", "type", "words",
				    "bits", "bit", "div", "mul", "scale", "digits", "enum", "group",
				    "min_version", "before_version", "writable", "writeonly", "min", "max" }, pw);
			}
			if (j.contains("group")) {
				String g = get_string(j["group"], pw + " group");
				p.group = g.c_str();
				if (desc.groups.find(p.group) == desc.groups.end()) {
					throw Error(S + pw + ": unknown group \"" + g + "\"");
				}
			}
			parse_versions(j, pw, p);
			if (p.is_const) {
				return p;
			}
			if (!j.contains("table") || !j.contains("addr")) {
				throw Error(S + pw + ": table and addr are required");
			}
			p.table = get_table(j["table"], pw);
			int64_t addr = get_int(j["addr"], pw + " addr");
			if (j.contains("count")) {
				int64_t count = get_int(j["count"], pw + " count");
				if (count < 1 || count > 2000) {
					throw Error(S + pw + ": invalid count");
				}
				p.count = count;
				p.array = true;
			}
			if (j.contains("array")) {
				if (!j["array"].is_boolean()) {
					throw Error(S + pw + ": array must be true or false");
				}
				p.array = (bool)j["array"];
			}
			String type;
			if (j.contains("type")) {
				type = get_string(j["type"], pw + " type");
			} else {
				type = p.is_bit() ? "bool" : "u16";
			}
			struct { const char* name; DevPoint::Type type; int words; } types[] = {
				{ "bool", DevPoint::Type::boolean, 1 },
				{ "u16", DevPoint::Type::u16, 1 },
				{ "s16", DevPoint::Type::s16, 1 },
				{ "u32", DevPoint::Type::u32, 2 },
				{ "s32", DevPoint::Type::s32, 2 },
				{ "u64", DevPoint::Type::u64, 4 },
				{ "s64", DevPoint::Type::s64, 4 },
				{ "f32", DevPoint::Type::f32, 2 },
			};
			bool found = false;
			for (const auto& t : types) {
				if (type == t.name) {
					p.type = t.type;
					p.words = t.words;
					found = true;
				}
			}
			if (!found) {
				throw Error(S + pw + ": unknown type \"" + type + "\"");
			}
			if (p.is_bit() != (p.type == DevPoint::Type::boolean)) {
				throw Error(S + pw + ": coil and discrete need type bool, registers a numeric type");
			}
			if (j.contains("words")) {
				String w = get_string(j["words"], pw + " words");
				if (w == "lo-hi") {
					p.lo_first = true;
				} else if (w != "hi-lo") {
					throw Error(S + pw + ": words must be \"hi-lo\" or \"lo-hi\"");
				}
			}
			if (addr < 0 || addr + p.span() - 1 > 65535) {
				throw Error(S + pw + ": address out of range");
			}
			p.addr = addr;
			bool is_unsigned = (p.type == DevPoint::Type::u16 || p.type == DevPoint::Type::u32);
			if (j.contains("bit")) {
				if (j.contains("bits")) {
					throw Error(S + pw + ": either bit or bits");
				}
				p.bit_lo = p.bit_hi = get_int(j["bit"], pw + " bit");
				p.as_bool = true;
				if (!is_unsigned || p.bit_lo < 0 || p.bit_lo >= p.words * 16) {
					throw Error(S + pw + ": bit needs u16/u32 and 0 <= bit < width");
				}
			}
			if (j.contains("bits")) {
				const JSON& b = j["bits"];
				if (!b.is_array() || b.get_array().size() != 2) {
					throw Error(S + pw + ": bits must be [first, last]");
				}
				p.bit_lo = get_int(b[(int64_t)0], pw + " bits");
				p.bit_hi = get_int(b[(int64_t)1], pw + " bits");
				if (!is_unsigned || p.bit_lo < 0 || p.bit_hi < p.bit_lo || p.bit_hi >= p.words * 16) {
					throw Error(S + pw + ": bits need u16/u32 and 0 <= first <= last < width");
				}
			}
			if ((int)j.contains("div") + (int)j.contains("mul") + (int)j.contains("scale") > 1) {
				throw Error(S + pw + ": only one of div, mul and scale");
			}
			if (j.contains("div")) {
				p.scale_ops.push_back({ '/', get_double(j["div"], pw + " div") });
			}
			if (j.contains("mul")) {
				p.scale_ops.push_back({ '*', get_double(j["mul"], pw + " mul") });
			}
			if (j.contains("scale")) {
				// steps applied in order, e.g. "/1024 *1.1 *11" or "-0.706 /0.001721"
				String sc = get_string(j["scale"], pw + " scale");
				const char* c = sc.c_str();
				while (*c != '\0') {
					if (*c == ' ') {
						c++;
						continue;
					}
					char op = *c++;
					char* end;
					double v = strtod(c, &end);
					if (strchr("*/+-", op) == NULL || end == c || (*end != ' ' && *end != '\0')) {
						throw Error(S + pw + ": scale must be steps like \"/1024 *1.1 +27\"");
					}
					p.scale_ops.push_back({ op, v });
					c = end;
				}
				if (p.scale_ops.empty()) {
					throw Error(S + pw + ": empty scale");
				}
			}
			for (const auto& [op, v] : p.scale_ops) {
				if ((op == '*' || op == '/') && (v == 0 || !std::isfinite(v))) {
					throw Error(S + pw + ": invalid factor in div, mul or scale");
				}
			}
			if (p.as_bool && p.scaled()) {
				throw Error(S + pw + ": bit can't be scaled");
			}
			if (j.contains("digits")) {
				p.digits = get_int(j["digits"], pw + " digits");
				if (p.digits < 0 || p.digits > 15) {
					throw Error(S + pw + ": invalid digits");
				}
			}
			if (p.digits >= 0 && !p.scaled()) {
				throw Error(S + pw + ": digits only with div, mul, scale or f32");
			}
			if (j.contains("enum")) {
				if (p.type == DevPoint::Type::boolean || p.type == DevPoint::Type::f32 ||
				    p.words > 2 || p.scaled() || p.as_bool) {
					throw Error(S + pw + ": enum needs an unscaled 16 or 32 bit integer");
				}
				if (!j["enum"].is_object()) {
					throw Error(S + pw + ": enum must be an object");
				}
				// values are texts, numbers or true/false, "default" is used
				// for raw values without an entry
				for (const auto& [key, value] : j["enum"].get_object()) {
					if (!value.is_string() && !value.is_number() && !value.is_boolean()) {
						throw Error(S + pw + ": enum values must be texts, numbers or true/false");
					}
					if (key == "default") {
						p.has_enum_default = true;
						p.enum_default = value;
						continue;
					}
					JSON k;
					k = key;
					p.enums[get_int(k, pw + " enum key")] = value;
				}
				if (p.enums.empty()) {
					throw Error(S + pw + ": empty enum");
				}
			}
			for (const char* key : { "writable", "writeonly" }) {
				if (j.contains(key) && !j[key].is_boolean()) {
					throw Error(S + pw + ": " + key + " must be true or false");
				}
			}
			if (j.contains("writable")) {
				p.writable = (bool)j["writable"];
			}
			if (j.contains("writeonly")) {
				p.writeonly = (bool)j["writeonly"];
				if (p.writeonly) {
					p.writable = true;
				}
			}
			if (j.contains("min")) {
				p.has_min = true;
				p.min = get_double(j["min"], pw + " min");
			}
			if (j.contains("max")) {
				p.has_max = true;
				p.max = get_double(j["max"], pw + " max");
			}
			if (p.writable) {
				if (p.table != DevTable::coil && p.table != DevTable::holding) {
					throw Error(S + pw + ": only coil and holding can be writable");
				}
				if (p.bit_lo >= 0) {
					throw Error(S + pw + ": bit fields can't be written");
				}
				if (p.path.size() != 1) {
					throw Error(S + pw + ": writable points need a plain name");
				}
			}
			return p;
		}

		// output positions of the values of a point, one per element; each
		// step ends with a separator, so a position is a prefix of another one
		// exactly when it lies on the way to it
		// is there a version that has both points
		bool same_version(const DevVersions& a, const DevVersions& b)
		{
			// the higher min_version is the first candidate
			uint32_t major = 0;
			uint32_t minor = 0;
			for (const DevVersions* p : { &a, &b }) {
				if (p->has_min_version && (p->min_major > major ||
				    (p->min_major == major && p->min_minor > minor))) {
					major = p->min_major;
					minor = p->min_minor;
				}
			}
			return a.in_version(major, minor) && b.in_version(major, minor);
		}

		std::vector<std::string> leaf_keys(const DevPoint& p)
		{
			std::string base;
			for (size_t i = 0; i + 1 < p.path.size(); i++) {
				const auto& seg = p.path[i];
				base += seg.is_index ? "#" + std::to_string(seg.index) : "k" + std::string(seg.key.c_str());
				base += '\x1f';
			}
			const auto& last = p.path.back();
			std::vector<std::string> ret;
			if (!p.array) {
				ret.push_back(base + (last.is_index ? "#" + std::to_string(last.index) :
				    "k" + std::string(last.key.c_str())) + '\x1f');
			} else if (last.is_index) {
				for (int x = 0; x < p.count; x++) {
					ret.push_back(base + "#" + std::to_string(last.index + x) + '\x1f');
				}
			} else {
				std::string arr = base + "k" + std::string(last.key.c_str()) + '\x1f';
				for (int x = 0; x < p.count; x++) {
					ret.push_back(arr + "#" + std::to_string(x) + '\x1f');
				}
			}
			return ret;
		}

		bool in_block(const DeviceDesc& desc, DevTable t, int addr)
		{
			for (const auto& b : desc.write_blocks) {
				if (b.table == t && addr >= b.start && addr < b.start + b.count) {
					return true;
				}
			}
			return false;
		}

		std::shared_ptr<DeviceDesc> parse_desc(const String& path)
		{
			auto desc = std::make_shared<DeviceDesc>();
			desc->filename = path;
			JSON j = resolve_includes(path);
			check_keys(j, { "match", "limits", "groups", "points", "write_blocks", "handler" }, "device file");

			if (!j.contains("match")) {
				throw Error("match missing");
			}
			check_keys(j["match"], { "vendor", "product" }, "match");
			if (!j["match"].contains("vendor") || !j["match"].contains("product")) {
				throw Error("match needs vendor and product");
			}
			desc->vendors = get_matches(j["match"]["vendor"], "match vendor");
			desc->products = get_matches(j["match"]["product"], "match product");

			if (j.contains("limits")) {
				const JSON& l = j["limits"];
				check_keys(l, { "read_registers", "read_bits", "max_gap", "write_functions", "holes" }, "limits");
				if (l.contains("read_registers")) {
					desc->read_registers = get_int(l["read_registers"], "limits read_registers");
					if (desc->read_registers < 1 || desc->read_registers > 125) {
						throw Error("limits read_registers must be 1..125");
					}
				}
				if (l.contains("read_bits")) {
					desc->read_bits = get_int(l["read_bits"], "limits read_bits");
					if (desc->read_bits < 1 || desc->read_bits > 2000) {
						throw Error("limits read_bits must be 1..2000");
					}
				}
				if (l.contains("max_gap")) {
					desc->max_gap = get_int(l["max_gap"], "limits max_gap");
					if (desc->max_gap < 0) {
						throw Error("limits max_gap must not be negative");
					}
				}
				if (l.contains("write_functions")) {
					desc->write_functions.clear();
					if (!l["write_functions"].is_array()) {
						throw Error("limits write_functions must be an array");
					}
					for (const auto& f : l["write_functions"].get_array()) {
						int fc = get_int(f, "limits write_functions");
						if (fc != 5 && fc != 6 && fc != 15 && fc != 16) {
							throw Error("limits write_functions: only 5, 6, 15 and 16");
						}
						desc->write_functions.insert(fc);
					}
				}
				if (l.contains("holes")) {
					for (const auto& [key, value] : l["holes"].get_object()) {
						JSON k;
						k = key;
						DevTable t = get_table(k, "limits holes");
						if (!value.is_array()) {
							throw Error("limits holes: list of [first, last] expected");
						}
						for (const auto& h : value.get_array()) {
							if (!h.is_array() || h.get_array().size() != 2) {
								throw Error("limits holes: [first, last] expected");
							}
							int a = get_int(h[(int64_t)0], "limits holes");
							int b = get_int(h[(int64_t)1], "limits holes");
							if (a > b) {
								throw Error("limits holes: first > last");
							}
							desc->holes[t].push_back({ a, b });
						}
					}
				}
			}

			if (j.contains("groups")) {
				for (const auto& [key, value] : j["groups"].get_object()) {
					check_keys(value, { "poll" }, S + "group \"" + key + "\"");
					DevGroup g;
					if (value.contains("poll")) {
						const JSON& poll = value["poll"];
						if (poll.is_string() && poll.get_str() == "once") {
							g.once = true;
						} else {
							g.interval = get_double(poll, S + "group \"" + key + "\" poll");
							if (g.interval < 0) {
								throw Error(S + "group \"" + key + "\": poll must be \"once\" or seconds");
							}
						}
					}
					desc->groups[key.c_str()] = g;
				}
			}

			if (j.contains("write_blocks")) {
				if (desc->write_functions.count(16) == 0) {
					throw Error("write_blocks need write function 16");
				}
				for (const auto& b : j["write_blocks"].get_array()) {
					check_keys(b, { "table", "start", "count" }, "write_blocks");
					DevWriteBlock wb;
					wb.table = get_table(b["table"], "write_blocks");
					if (wb.table != DevTable::holding) {
						throw Error("write_blocks: only holding registers");
					}
					int64_t start = get_int(b["start"], "write_blocks start");
					int64_t count = get_int(b["count"], "write_blocks count");
					if (count < 1 || count > 123 || start < 0 || start + count - 1 > 65535 ||
					    count > desc->read_registers) {
						throw Error("write_blocks: invalid start/count");
					}
					wb.start = start;
					wb.count = count;
					desc->write_blocks.push_back(wb);
				}
			}

			if (j.contains("points") && !j["points"].is_array()) {
				throw Error("points must be an array");
			}
			// output positions of all values with the index of the point, to
			// find points that would overwrite each other
			std::vector<std::pair<std::string, size_t>> leaves;
			if (!j.contains("points")) {
				j["points"] = Array<JSON>();
			}
			for (const auto& pj : j["points"].get_array()) {
				DevPoint p = parse_point(pj, S + "point " + (int64_t)desc->points.size(), *desc);
				String pw = S + "point \"" + p.name + "\"";
				for (const auto& q : desc->points) {
					if (p.path.size() == 1 && q.path.size() == 1 && p.name == q.name && same_version(p, q)) {
						throw Error(S + pw + ": duplicate name");
					}
				}
				std::vector<std::string> own = leaf_keys(p);
				for (const auto& leaf : own) {
					// a leaf must neither be another leaf nor lie inside one
					// or contain one, unless no version has both points
					for (const auto& [other, idx] : leaves) {
						size_t len = std::min(leaf.size(), other.size());
						if (leaf.compare(0, len, other, 0, len) == 0 && same_version(p, desc->points[idx])) {
							throw Error(S + pw + ": same output position as point \"" + desc->points[idx].name + "\"");
						}
					}
				}
				for (const auto& leaf : own) {
					leaves.push_back({ leaf, desc->points.size() });
				}
				if (p.is_const) {
					desc->points.push_back(p);
					continue;
				}
				int limit = p.is_bit() ? desc->read_bits : desc->read_registers;
				if (p.span() > limit) {
					throw Error(S + pw + ": larger than the read limit");
				}
				for (const auto& h : desc->holes[p.table]) {
					if (h.first <= p.addr + p.span() - 1 && h.second >= p.addr) {
						throw Error(S + pw + ": inside a hole");
					}
				}
				if (p.writable) {
					const auto& wf = desc->write_functions;
					bool first_in = in_block(*desc, p.table, p.addr);
					bool last_in = in_block(*desc, p.table, p.addr + p.span() - 1);
					if (first_in != last_in) {
						throw Error(S + pw + ": crosses the border of a write block");
					}
					if (p.table == DevTable::coil) {
						if (wf.count(5) == 0 && wf.count(15) == 0) {
							throw Error(S + pw + ": coil writes need function 5 or 15");
						}
					} else if (!first_in) {
						if (p.words > 1 && wf.count(16) == 0) {
							throw Error(S + pw + ": multi register values need function 16");
						}
						if (wf.count(6) == 0 && wf.count(16) == 0) {
							throw Error(S + pw + ": register writes need function 6 or 16");
						}
					}
				}
				desc->points.push_back(p);
			}

			if (j.contains("handler")) {
				auto add = [&](const DevHandlerRef& h) {
					if (!handler_exists(h.name)) {
						throw Error(S + "unknown handler \"" + h.name + "\"");
					}
					desc->handlers.push_back(h);
				};
				if (j["handler"].is_array()) {
					// different handlers depending on the device version
					for (const auto& hj : j["handler"].get_array()) {
						check_keys(hj, { "name", "min_version", "before_version" }, "handler");
						if (!hj.contains("name")) {
							throw Error("handler: name is required");
						}
						DevHandlerRef h;
						h.name = get_string(hj["name"], "handler name");
						parse_versions(hj, S + "handler \"" + h.name + "\"", h);
						add(h);
					}
				} else {
					DevHandlerRef h;
					h.name = get_string(j["handler"], "handler");
					add(h);
				}
			}
			return desc;
		}

		// ----- reading -----

		struct Range {
			DevTable table;
			int start;
			int end;	// inclusive
			std::vector<size_t> points;
		};

		uint64_t gather(const uint16_t* regs, int words, bool lo_first)
		{
			uint64_t v = 0;
			for (int i = 0; i < words; i++) {
				uint16_t w = lo_first ? regs[words - 1 - i] : regs[i];
				v = (v << 16) | w;
			}
			return v;
		}

		bool is_signed(DevPoint::Type t)
		{
			return t == DevPoint::Type::s16 || t == DevPoint::Type::s32 || t == DevPoint::Type::s64;
		}

		// published value from the raw value
		double scale(const DevPoint& p, double v)
		{
			for (const auto& [op, x] : p.scale_ops) {
				switch (op) {
				case '*': v = v * x; break;
				case '/': v = v / x; break;
				case '+': v = v + x; break;
				case '-': v = v - x; break;
				}
			}
			return v;
		}

		// raw value from the published value, the steps reversed
		double unscale(const DevPoint& p, double v)
		{
			for (auto it = p.scale_ops.rbegin(); it != p.scale_ops.rend(); ++it) {
				switch (it->first) {
				case '*': v = v / it->second; break;
				case '/': v = v * it->second; break;
				case '+': v = v - it->second; break;
				case '-': v = v + it->second; break;
				}
			}
			return v;
		}

		// value of one element, false if there is none (no matching enum)
		bool decode(const DevPoint& p, const uint16_t* regs, JSON& out)
		{
			uint64_t raw = gather(regs, p.words, p.lo_first);
			int width = p.words * 16;
			if (p.bit_lo >= 0) {
				int n = p.bit_hi - p.bit_lo + 1;
				uint64_t mask = (n >= 64) ? UINT64_MAX : ((uint64_t)1 << n) - 1;
				raw = (raw >> p.bit_lo) & mask;
			}
			if (p.as_bool) {
				out = raw != 0;
				return true;
			}
			int digits = (p.digits >= 0) ? p.digits : 3;
			if (p.type == DevPoint::Type::f32) {
				uint32_t i = raw;
				float f;
				memcpy(&f, &i, sizeof(f));
				out = d_to_json(scale(p, f), digits);
				return true;
			}
			int64_t sval = 0;
			bool sgn = is_signed(p.type) && p.bit_lo < 0;
			if (sgn) {
				if (width < 64 && (raw & ((uint64_t)1 << (width - 1)))) {
					sval = (int64_t)(raw | (UINT64_MAX << width));
				} else {
					sval = (int64_t)raw;
				}
			}
			if (!p.enums.empty()) {
				auto it = p.enums.find(sgn ? sval : (int64_t)raw);
				if (it != p.enums.end()) {
					out = it->second;
					return true;
				}
				if (p.has_enum_default) {
					out = p.enum_default;
					return true;
				}
				return false;
			}
			if (p.scaled()) {
				out = d_to_json(scale(p, sgn ? (double)sval : (double)raw), digits);
				return true;
			}
			if (sgn) {
				out.set_number(S + sval);
			} else {
				out.set_number(S + raw);
			}
			return true;
		}

		void store_value(const DevPoint& p, size_t idx, DevState& state, const SArray<bool>* bits, const SArray<uint16_t>* regs, int offset)
		{
			JSON value;
			bool have = false;
			if (p.array) {
				Array<JSON> arr;
				for (int x = 0; x < p.count; x++) {
					JSON e;
					if (bits) {
						e = (*bits)[offset + x];
					} else if (!decode(p, &(*regs)[offset + x * p.words], e)) {
						e.set_null();
					}
					arr[x] = e;
				}
				value = arr;
				have = true;
			} else if (bits) {
				value = (*bits)[offset];
				have = true;
			} else {
				have = decode(p, &(*regs)[offset], value);
			}
			if (have) {
				state.values[idx] = value;
			} else {
				state.values.erase(idx);
			}
		}

		void read_range(const DeviceDesc& desc, DevState& state, Modbus& mb, uint8_t address, const String& label, const Range& r)
		{
			int count = r.end - r.start + 1;
			try {
				if (r.table == DevTable::coil || r.table == DevTable::discrete) {
					SArray<bool> bits = (r.table == DevTable::coil) ?
					    mb.read_coils(address, r.start, count) :
					    mb.read_discrete_inputs(address, r.start, count);
					for (size_t idx : r.points) {
						const DevPoint& p = desc.points[idx];
						store_value(p, idx, state, &bits, NULL, p.addr - r.start);
					}
				} else {
					SArray<uint16_t> regs = (r.table == DevTable::input) ?
					    mb.read_input_registers(address, r.start, count) :
					    mb.read_holding_registers(address, r.start, count);
					for (size_t idx : r.points) {
						const DevPoint& p = desc.points[idx];
						store_value(p, idx, state, NULL, &regs, p.addr - r.start);
					}
				}
			} catch (Modbus::Error& e) {
				// a device may refuse reads over registers it doesn't have or
				// more registers than it can handle, read the points one by one
				// from now on
				int code = e.get_errno();
				if ((code != 2 && code != 3) || r.points.size() < 2) {
					throw;
				}
				syslog(LOG_NOTICE, "%s: combined read of %s %d..%d refused (%s), reading its points separately, see limits in %s",
				    label.c_str(), table_name(r.table), r.start, r.end, e.what(), desc.filename.c_str());
				for (size_t idx : r.points) {
					state.standalone.insert(idx);
				}
				for (size_t idx : r.points) {
					const DevPoint& p = desc.points[idx];
					Range single = { r.table, p.addr, p.addr + p.span() - 1, { idx } };
					read_range(desc, state, mb, address, label, single);
				}
			}
		}

		bool crosses_hole(const DeviceDesc& desc, DevTable t, int start, int end)
		{
			auto it = desc.holes.find(t);
			if (it == desc.holes.end()) {
				return false;
			}
			for (const auto& h : it->second) {
				if (h.first <= end && h.second >= start) {
					return true;
				}
			}
			return false;
		}

		// combines the points into as few reads as the limits allow
		std::vector<Range> plan(const DeviceDesc& desc, const DevState& state, const std::vector<size_t>& due)
		{
			std::vector<Range> ret;
			for (DevTable t : { DevTable::coil, DevTable::discrete, DevTable::input, DevTable::holding }) {
				std::vector<Range> single;
				for (size_t idx : due) {
					const DevPoint& p = desc.points[idx];
					if (p.table == t) {
						single.push_back({ t, p.addr, p.addr + p.span() - 1, { idx } });
					}
				}
				std::stable_sort(single.begin(), single.end(), [](const Range& a, const Range& b) {
					return a.start < b.start;
				});
				int limit = (t == DevTable::coil || t == DevTable::discrete) ? desc.read_bits : desc.read_registers;
				bool open = false;
				Range cur;
				for (const auto& r : single) {
					bool alone = state.standalone.count(r.points[0]) != 0;
					if (open && !alone && state.standalone.count(cur.points[0]) == 0) {
						int end = std::max(cur.end, r.end);
						if (r.start <= cur.end + 1 + desc.max_gap &&
						    end - cur.start + 1 <= limit &&
						    !crosses_hole(desc, t, cur.start, end)) {
							cur.end = end;
							cur.points.push_back(r.points[0]);
							continue;
						}
					}
					if (open) {
						ret.push_back(cur);
					}
					cur = r;
					open = true;
				}
				if (open) {
					ret.push_back(cur);
				}
			}
			return ret;
		}

		// ----- writing -----

		// raw register words of one element
		void encode(const DevPoint& p, const JSON& value, std::vector<uint16_t>& words)
		{
			String pw = S + "\"" + p.name + "\"";
			uint64_t raw;
			double v = 0;
			bool found = false;
			if (!p.enums.empty()) {
				String text = value.generate();
				for (const auto& [key, label] : p.enums) {
					if (label.generate() == text) {
						v = key;
						found = true;
						break;
					}
				}
				if (!found && !value.is_number()) {
					throw Error(S + pw + ": unknown value " + text);
				}
			}
			if (found) {
				// raw value from the enum
			} else if (value.is_number()) {
				v = value.get_numstr().getd();
			} else {
				throw Error(S + pw + ": number expected");
			}
			if (!found && ((p.has_min && v < p.min) || (p.has_max && v > p.max))) {
				throw Error(S + pw + ": " + value.generate() + " out of range");
			}
			if (p.type == DevPoint::Type::f32) {
				float f = unscale(p, v);
				uint32_t i;
				memcpy(&i, &f, sizeof(i));
				raw = i;
			} else {
				bool scaled = p.scaled() && !found;
				if (scaled) {
					v = unscale(p, v);
				}
				double r = std::round(v);
				if (!scaled && r != v) {
					throw Error(S + pw + ": integer expected");
				}
				int width = p.words * 16;
				if (is_signed(p.type)) {
					double lo = -std::ldexp(1.0, width - 1);
					double hi = std::ldexp(1.0, width - 1);
					if (r < lo || r >= hi) {
						throw Error(S + pw + ": " + value.generate() + " out of range");
					}
					raw = (uint64_t)(int64_t)r;
				} else {
					if (r < 0 || r >= std::ldexp(1.0, width)) {
						throw Error(S + pw + ": " + value.generate() + " out of range");
					}
					raw = (uint64_t)r;
				}
			}
			words.resize(p.words);
			for (int i = 0; i < p.words; i++) {
				// i counts from the most significant word
				uint16_t w = raw >> ((p.words - 1 - i) * 16);
				if (p.lo_first) {
					words[p.words - 1 - i] = w;
				} else {
					words[i] = w;
				}
			}
		}

		// runs of consecutive addresses
		template <class T>
		std::vector<std::pair<int, SArray<T>>> runs(const std::map<int, T>& values, int maxlen)
		{
			std::vector<std::pair<int, SArray<T>>> ret;
			for (const auto& [addr, val] : values) {
				if (ret.empty() || ret.back().first + (int)ret.back().second.size() != addr ||
				    (int)ret.back().second.size() >= maxlen) {
					ret.push_back({ addr, SArray<T>() });
				}
				ret.back().second.push_back(val);
			}
			return ret;
		}

		void execute_writes(const DeviceDesc& desc, Modbus& mb, uint8_t address,
		    std::map<int, uint16_t>& regs, std::map<int, bool>& coils)
		{
			const auto& wf = desc.write_functions;
			// a block is read, modified and written as a whole
			for (const auto& b : desc.write_blocks) {
				bool any = false;
				for (const auto& [addr, val] : regs) {
					(void)val;
					if (addr >= b.start && addr < b.start + b.count) {
						any = true;
						break;
					}
				}
				if (!any) {
					continue;
				}
				SArray<uint16_t> data = mb.read_holding_registers(address, b.start, b.count);
				for (auto it = regs.begin(); it != regs.end();) {
					if (it->first >= b.start && it->first < b.start + b.count) {
						data[it->first - b.start] = it->second;
						it = regs.erase(it);
					} else {
						++it;
					}
				}
				mb.write_registers(address, b.start, data);
			}
			for (auto& [start, data] : runs(regs, 123)) {
				if (data.size() == 1 && wf.count(6)) {
					mb.write_register(address, start, data[0]);
				} else if (wf.count(16)) {
					mb.write_registers(address, start, data);
				} else {
					for (size_t i = 0; i < data.size(); i++) {
						mb.write_register(address, start + (int)i, data[i]);
					}
				}
			}
			for (auto& [start, data] : runs(coils, 1968)) {
				if (data.size() == 1 && wf.count(5)) {
					mb.write_coil(address, start, data[0]);
				} else if (wf.count(15)) {
					mb.write_coils(address, start, data);
				} else {
					for (size_t i = 0; i < data.size(); i++) {
						mb.write_coil(address, start + (int)i, data[i]);
					}
				}
			}
		}

		// the value of a point at its position in the output, arrays are
		// filled element by element, so that several points can share one
		JSON& step(JSON& node, const DevPathSeg& seg)
		{
			if (seg.is_index) {
				if (!node.is_array()) {
					node = Array<JSON>();
				}
				return node.get_array()[seg.index];
			}
			if (!node.is_object()) {
				node = AArray<JSON>();
			}
			return node.get_object()[seg.key];
		}

		void publish(JSON& out, const DevPoint& p, const JSON& value)
		{
			JSON* node = &out;
			for (size_t i = 0; i + 1 < p.path.size(); i++) {
				node = &step(*node, p.path[i]);
			}
			const DevPathSeg& last = p.path.back();
			if (!p.array) {
				step(*node, last) = value;
				return;
			}
			JSON* arr;
			int64_t first = 0;
			if (last.is_index) {
				arr = node;
				first = last.index;
			} else {
				arr = &step(*node, last);
			}
			if (!arr->is_array()) {
				*arr = Array<JSON>();
			}
			const auto& src = value.get_array();
			auto& dst = arr->get_array();
			for (int64_t x = 0; x <= src.max; x++) {
				dst[first + x] = src[x];
			}
		}
	}

	bool
	DevMatch::matches(const String& name) const
	{
		if (!regex) {
			return name == text;
		}
		// the whole name, else "Tracer" would also match "MyTracer2"
		return name.re_comp(S + "^(" + text + ")$");
	}

	// vendor and product are names, or the regular expressions of another device
	// file: these are only compared, two different ones can match the same names
	int
	DeviceDesc::match_level(const DevMatch& vendor, const DevMatch& product) const
	{
		auto level = [](const std::vector<DevMatch>& list, const DevMatch& m) {
			if (std::find(list.begin(), list.end(), m) != list.end()) {
				return m.regex ? 1 : 2;
			}
			if (!m.regex) {
				for (const auto& e : list) {
					if (e.regex && e.matches(m.text)) {
						return 1;
					}
				}
			}
			return 0;
		};
		return std::min(level(vendors, vendor), level(products, product));
	}

	bool
	DeviceDesc::matches(const String& vendor, const String& product) const
	{
		return match_level({ vendor, false }, { product, false }) > 0;
	}

	std::shared_ptr<const DeviceDesc>
	devicefile_load(const String& path)
	{
		std::lock_guard<std::mutex> lock(registry_mtx);
		auto it = files.find(path.c_str());
		if (it != files.end()) {
			return it->second;
		}
		std::shared_ptr<const DeviceDesc> desc;
		try {
			desc = parse_desc(path);
		} catch (std::exception& e) {
			throw Error(S + "device file " + path + ": " + e.what());
		}
		files[path.c_str()] = desc;
		return desc;
	}

	void
	devicefiles_load_dirs(const std::vector<String>& dirs)
	{
		std::lock_guard<std::mutex> load_lock(load_mtx);
		{
			std::lock_guard<std::mutex> lock(registry_mtx);
			search_dirs = dirs;
			registry.clear();
			dirs_loaded = true;
		}
		// file name -> directory position and path, a file in a later
		// directory replaces the one with the same name
		std::map<std::string, std::pair<size_t, String>> found;
		for (size_t pos = 0; pos < dirs.size(); pos++) {
			const String& dir = dirs[pos];
			DIR* d = opendir(dir.c_str());
			if (d == NULL) {
				if (errno == ENOENT) {
					continue;
				}
				throw Error(S + "device directory " + dir + ": " + strerror(errno));
			}
			struct dirent* de;
			while ((de = readdir(d)) != NULL) {
				std::string n = de->d_name;
				if (n.size() > 5 && n.compare(n.size() - 5, 5, ".json") == 0 && n[0] != '.') {
					auto it = found.find(n);
					if (it != found.end()) {
						syslog(LOG_INFO, "device file %s replaces %s", (dir + "/" + n.c_str()).c_str(),
						    it->second.second.c_str());
					}
					found[n] = { pos, dir + "/" + n.c_str() };
				}
			}
			closedir(d);
		}
		auto contains = [](const std::vector<DevMatch>& list, const DevMatch& m) {
			return std::find(list.begin(), list.end(), m) != list.end();
		};
		for (const auto& [n, entry] : found) {
			(void)n;
			const auto& [pos, path] = entry;
			auto desc = devicefile_load(path);
			std::lock_guard<std::mutex> lock(registry_mtx);
			for (const auto& [opos, other] : registry) {
				// the names of this file and those of the other one, a name
				// can also match a regular expression
				for (const auto& names : { desc, other }) {
					for (const auto& v : names->vendors) {
						for (const auto& p : names->products) {
							const int level = desc->match_level(v, p);
							const int olevel = other->match_level(v, p);
							if (level == 0 || olevel == 0) {
								continue;
							}
							if (names == other && contains(desc->vendors, v) && contains(desc->products, p)) {
								// in both files, already seen
								continue;
							}
							if (opos == pos) {
								if (level == olevel) {
									throw Error(S + "device files " + other->filename + " and " + path +
									    " both match " + v.text + " " + p.text);
								}
								// the exact name is used
								continue;
							}
							const String& winner = (pos > opos) ? path : other->filename;
							const String& loser = (pos > opos) ? other->filename : path;
							syslog(LOG_INFO, "device file %s is used for %s %s instead of %s",
							    winner.c_str(), v.text.c_str(), p.text.c_str(), loser.c_str());
						}
					}
				}
			}
			registry.push_back({ pos, desc });
		}
	}

	std::shared_ptr<const DeviceDesc>
	devicefile_find(const String& vendor, const String& product)
	{
		bool loaded;
		{
			std::lock_guard<std::mutex> lock(registry_mtx);
			loaded = dirs_loaded;
		}
		if (!loaded) {
			devicefiles_load_dirs(devicefiles_default_dirs());
		}
		std::lock_guard<std::mutex> lock(registry_mtx);
		// the last directory first, then an exact name before a regular expression
		std::shared_ptr<const DeviceDesc> ret;
		std::shared_ptr<const DeviceDesc> same;
		std::pair<size_t, int> best;
		for (const auto& [pos, desc] : registry) {
			const std::pair<size_t, int> cur(pos, desc->match_level({ vendor, false }, { product, false }));
			if (cur.second == 0) {
				continue;
			}
			if (ret == nullptr || cur > best) {
				ret = desc;
				same = nullptr;
				best = cur;
			} else if (cur == best) {
				same = desc;
			}
		}
		if (same != nullptr) {
			// only found here, if different regular expressions match
			throw Error(S + "device files " + ret->filename + " and " + same->filename +
			    " both match " + vendor + " " + product);
		}
		return ret;
	}

	// ----- public functions -----

	bool
	DevVersions::in_version(uint32_t major, uint32_t minor) const
	{
		if (has_min_version && (major < min_major ||
		    (major == min_major && minor < min_minor))) {
			return false;
		}
		return !has_before_version || major < before_major ||
		    (major == before_major && minor < before_minor);
	}

	String
	DevPoint::key() const
	{
		if (path.size() == 1 && !path[0].is_index) {
			return name;
		}
		Array<JSON> arr;
		for (const auto& seg : path) {
			JSON j;
			if (seg.is_index) {
				j = seg.index;
			} else {
				j = seg.key;
			}
			arr.push_back(j);
		}
		JSON ret;
		ret = arr;
		return ret.generate();
	}

	void
	devhandler_register(const String& name, DevHandler func)
	{
		std::lock_guard<std::mutex> lock(registry_mtx);
		handlers()[name.c_str()] = func;
	}

	std::vector<String>
	devicefiles_default_dirs()
	{
		return { BWCTMB_DEVICE_DIR, BWCTMB_LOCAL_DEVICE_DIR };
	}

	ModbusDevice::ModbusDevice(uint8_t naddress, const JSON& nconfig, const String& nlabel)
	{
		address = naddress;
		if (nconfig.is_object()) {
			config = nconfig;
		} else {
			config = AArray<JSON>();
		}
		label = nlabel;
		if (label.empty()) {
			label = S + "device " + (int)address;
		}
	}

	bool
	ModbusDevice::available(const DevVersions& p) const
	{
		uint32_t major = UINT32_MAX;
		uint32_t minor = UINT32_MAX;
		if (have_version) {
			parse_version(version, major, minor);
		}
		return p.in_version(major, minor);
	}

	bool
	ModbusDevice::identify(Modbus& mb)
	{
		auto get = [&](const char* key, uint8_t num, bool& have, String& val) {
			if (have) {
				return;
			}
			if (config.contains(key)) {
				String tmp = config[key];
				val = tmp;
			} else {
				val = mb.identification_auto(address, num, legacy_identification);
			}
			have = true;
		};
		get("vendor", 0, have_vendor, vendor);
		get("product", 1, have_product, product);
		if (!desc_done) {
			// a device file named in the config, else the one for the device
			if (config.contains("device_file")) {
				String file = config["device_file"];
				desc = devicefile_load(file);
			} else {
				desc = devicefile_find(vendor, product);
			}
			desc_done = true;
		}
		get("version", 2, have_version, version);
		apply_pending();
		return desc != nullptr;
	}

	void
	ModbusDevice::command(Modbus& mb, const JSON& cmd)
	{
		if (desc == nullptr) {
			throw Error(S + label + ": no device file");
		}
		if (!cmd.is_object()) {
			throw Error("command: object expected");
		}
		std::map<int, uint16_t> regs;
		std::map<int, bool> coils;
		std::set<std::string> groups;
		for (const auto& [key, value] : cmd.get_object()) {
			const DevPoint* pp = nullptr;
			for (const auto& p : desc->points) {
				if (p.path.size() == 1 && p.name == key && available(p)) {
					pp = &p;
					break;
				}
			}
			if (pp == nullptr || !pp->writable) {
				continue;
			}
			const DevPoint& p = *pp;
			// elements that are null or of the wrong type are left unchanged
			auto element = [&](const JSON& v, int x) {
				int addr = p.addr + x * p.words;
				if (p.is_bit()) {
					if (v.is_boolean()) {
						coils[addr] = (bool)v;
					}
					return;
				}
				if (!v.is_number() && !((v.is_string() || v.is_boolean()) && !p.enums.empty())) {
					return;
				}
				std::vector<uint16_t> words;
				encode(p, v, words);
				for (int i = 0; i < p.words; i++) {
					regs[addr + i] = words[i];
				}
			};
			if (p.array) {
				if (!value.is_array()) {
					throw Error(S + "\"" + p.name + "\": array expected");
				}
				const auto& arr = value.get_array();
				for (int64_t x = 0; x <= arr.max && x < p.count; x++) {
					element(arr[x], x);
				}
			} else {
				if (p.is_bit() ? !value.is_boolean() :
				    !(value.is_number() || ((value.is_string() || value.is_boolean()) && !p.enums.empty()))) {
					throw Error(S + "\"" + p.name + "\": wrong type");
				}
				element(value, 0);
			}
			groups.insert(p.group);
		}
		execute_writes(*desc, mb, address, regs, coils);
		// read the written values again with the next poll
		for (const auto& g : groups) {
			state.group_read.erase(g);
		}
	}

	std::vector<String>
	ModbusDevice::unwritable(const JSON& cmd) const
	{
		std::vector<String> ret;
		if (desc == nullptr || !cmd.is_object()) {
			return ret;
		}
		for (const auto& [key, value] : cmd.get_object()) {
			(void)value;
			bool ok = false;
			for (const auto& p : desc->points) {
				if (p.path.size() == 1 && p.name == key && p.writable && available(p)) {
					ok = true;
					break;
				}
			}
			if (!ok) {
				ret.push_back(key);
			}
		}
		return ret;
	}

	void
	ModbusDevice::poll(Modbus& mb, JSON& out)
	{
		if (desc == nullptr) {
			throw Error(S + label + ": no device file");
		}
		if (!out.is_object()) {
			out = AArray<JSON>();
		}
		double now = monotonic_now();
		std::vector<size_t> due;
		std::set<std::string> due_groups;
		for (size_t idx = 0; idx < desc->points.size(); idx++) {
			const DevPoint& p = desc->points[idx];
			if (!available(p) || !p.readable()) {
				continue;
			}
			bool is_due = true;
			if (!p.group.empty()) {
				auto last = state.group_read.find(p.group);
				if (last != state.group_read.end()) {
					const DevGroup& g = desc->groups.at(p.group);
					is_due = !g.once && now - last->second >= g.interval;
				}
				if (is_due) {
					due_groups.insert(p.group);
				}
			}
			if (is_due) {
				due.push_back(idx);
			}
		}
		for (const auto& r : plan(*desc, state, due)) {
			read_range(*desc, state, mb, address, label, r);
		}
		for (const auto& g : due_groups) {
			state.group_read[g] = now;
		}

		for (size_t idx = 0; idx < desc->points.size(); idx++) {
			const DevPoint& p = desc->points[idx];
			if (!available(p)) {
				continue;
			}
			if (p.is_const) {
				publish(out, p, p.const_value);
				continue;
			}
			auto it = state.values.find(idx);
			if (it != state.values.end()) {
				publish(out, p, it->second);
			}
		}
		for (const auto& ref : desc->handlers) {
			if (!available(ref)) {
				continue;
			}
			DevHandler h;
			{
				std::lock_guard<std::mutex> lock(registry_mtx);
				h = handlers().at(ref.name.c_str());
			}
			h(mb, address, config, out);
		}
	}

	JSON
	ModbusDevice::save() const
	{
		JSON ret;
		ret = AArray<JSON>();
		ret["format"] = (int64_t)1;
		ret["address"] = (int64_t)address;
		if (have_vendor) {
			ret["vendor"] = vendor;
		}
		if (have_product) {
			ret["product"] = product;
		}
		if (have_version) {
			ret["version"] = version;
		}
		ret["identification"] = legacy_identification ? "legacy" : "standard";
		if (desc == nullptr) {
			// nothing known about the points yet, keep what was restored
			if (pending.is_object()) {
				for (const char* key : { "device_file", "once", "once_groups", "standalone" }) {
					if (pending.contains(key)) {
						ret[key] = pending[key];
					}
				}
			}
			return ret;
		}
		ret["device_file"] = desc->filename;
		JSON once;
		once = AArray<JSON>();
		Array<JSON> standalone;
		for (size_t idx = 0; idx < desc->points.size(); idx++) {
			const DevPoint& p = desc->points[idx];
			if (!p.group.empty() && desc->groups.at(p.group).once) {
				auto it = state.values.find(idx);
				if (it != state.values.end()) {
					once[p.key()] = it->second;
				}
			}
			if (state.standalone.count(idx) != 0) {
				JSON k;
				k = p.key();
				standalone.push_back(k);
			}
		}
		// the "once" groups that were read, a value may still be missing
		// when the device returned something that can't be decoded
		Array<JSON> once_groups;
		for (const auto& [name, g] : desc->groups) {
			if (g.once && state.group_read.count(name) != 0) {
				JSON n;
				n = String(name.c_str());
				once_groups.push_back(n);
			}
		}
		ret["once"] = once;
		ret["once_groups"] = once_groups;
		ret["standalone"] = standalone;
		return ret;
	}

	void
	ModbusDevice::restore(const JSON& data)
	{
		if (!data.is_object() || !data.contains("format") || !data["format"].is_number() ||
		    data["format"].get_numstr() != "1") {
			return;
		}
		auto get = [&](const char* key, bool& have, String& val) {
			if (!config.contains(key) && data.contains(key) && data[key].is_string()) {
				val = data[key].get_str();
				have = true;
			}
		};
		get("vendor", have_vendor, vendor);
		get("product", have_product, product);
		get("version", have_version, version);
		if (data.contains("identification") && data["identification"].is_string()) {
			legacy_identification = data["identification"].get_str() == "legacy";
		}
		pending = data;
		if (desc_done && have_version) {
			apply_pending();
		}
	}

	// the saved point data, only if it belongs to the same device file
	void
	ModbusDevice::apply_pending()
	{
		if (!pending.is_object()) {
			return;
		}
		JSON data = pending;
		pending.set_null();
		if (desc == nullptr || !data.contains("device_file") || !data["device_file"].is_string() ||
		    data["device_file"].get_str() != desc->filename) {
			return;
		}
		std::map<std::string, size_t> bykey;
		for (size_t idx = 0; idx < desc->points.size(); idx++) {
			if (available(desc->points[idx])) {
				bykey[desc->points[idx].key().c_str()] = idx;
			}
		}
		if (data.contains("standalone") && data["standalone"].is_array()) {
			for (const auto& k : data["standalone"].get_array()) {
				if (k.is_string()) {
					auto it = bykey.find(k.get_str().c_str());
					if (it != bykey.end()) {
						state.standalone.insert(it->second);
					}
				}
			}
		}
		if (data.contains("once") && data["once"].is_object()) {
			const JSON& once = data["once"];
			for (size_t idx = 0; idx < desc->points.size(); idx++) {
				const DevPoint& p = desc->points[idx];
				if (!p.group.empty() && desc->groups.at(p.group).once && once.contains(p.key())) {
					state.values[idx] = once[p.key()];
				}
			}
		}
		if (data.contains("once_groups") && data["once_groups"].is_array()) {
			double now = monotonic_now();
			for (const auto& n : data["once_groups"].get_array()) {
				if (!n.is_string()) {
					continue;
				}
				auto it = desc->groups.find(n.get_str().c_str());
				if (it != desc->groups.end() && it->second.once) {
					state.group_read[it->first] = now;
				}
			}
		}
	}

	String
	DeviceCache::default_dir()
	{
		const char* xdg = getenv("XDG_CACHE_HOME");
		if (xdg != NULL && *xdg == '/') {
			return S + xdg + "/bwctmb";
		}
		const char* home = getenv("HOME");
		if (home != NULL && *home == '/') {
			return S + home + "/.cache/bwctmb";
		}
		return "";
	}

	String
	DeviceCache::path(const String& host, const String& port, uint8_t address) const
	{
		String name = S + host + "_" + port + "_" + (int)address + ".json";
		for (auto& c : name) {
			if (!isalnum((unsigned char)c) && c != '.' && c != '-' && c != '_' && c != ':') {
				c = '_';
			}
		}
		return dir + "/" + name;
	}

	bool
	DeviceCache::load(const String& host, const String& port, ModbusDevice& dev) const
	{
		if (!enabled()) {
			return false;
		}
		String file = path(host, port, dev.address);
		FILE* f = fopen(file.c_str(), "r");
		if (f == NULL) {
			return false;
		}
		std::string content;
		char buf[4096];
		size_t n;
		while ((n = fread(buf, 1, sizeof(buf), f)) > 0) {
			content.append(buf, n);
		}
		fclose(f);
		try {
			JSON data;
			if (!data.parse(String(content.c_str())) || !data.is_object() || !data.contains("address") ||
			    data["address"].get_numstr() != S + (int)dev.address) {
				return false;
			}
			dev.restore(data);
		} catch (std::exception& e) {
			syslog(LOG_WARNING, "ignoring device cache %s: %s", file.c_str(), e.what());
			return false;
		}
		return true;
	}

	void
	DeviceCache::remove(const String& host, const String& port, uint8_t address) const
	{
		if (enabled()) {
			unlink(path(host, port, address).c_str());
		}
	}

	void
	DeviceCache::save(const String& host, const String& port, const ModbusDevice& dev) const
	{
		if (!enabled()) {
			return;
		}
		// create the directory with its parents
		for (size_t pos = 1; pos != String::npos;) {
			pos = dir.find('/', pos + 1);
			String part = dir.substr(0, pos);
			if (mkdir(part.c_str(), 0777) != 0 && errno != EEXIST) {
				throw Error(S + "device cache " + part + ": " + strerror(errno));
			}
		}
		String file = path(host, port, dev.address);
		// a new file renamed over the old one, never a half written file
		String tmp = S + file + ".tmp." + (int64_t)getpid();
		FILE* f = fopen(tmp.c_str(), "w");
		if (f == NULL) {
			throw Error(S + "device cache " + tmp + ": " + strerror(errno));
		}
		String content = dev.save().generate(true);
		bool ok = fwrite(content.data(), 1, content.size(), f) == content.size();
		ok = (fclose(f) == 0) && ok;
		if (!ok || rename(tmp.c_str(), file.c_str()) != 0) {
			int err = errno;
			unlink(tmp.c_str());
			throw Error(S + "device cache " + file + ": " + strerror(err));
		}
	}

}
