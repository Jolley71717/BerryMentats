#include "trace/Report.h"

#include "trace/Host.h"
#include "trace/Mark.h"
#include "trace/Probes.h"
#include "trace/Threads.h"

#include "game/Info.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cmath>
#include <concepts>
#include <format>
#include <limits>
#include <map>
#include <type_traits>
#include <utility>

namespace Trace::Report
{
	namespace
	{
		// --- text ---

		// The length of the UTF-8 character a_text begins with, or 0 when it begins with none (a stray byte, a cut or overlong
		// one, half a surrogate pair).
		std::size_t CharacterAt(std::string_view a_text)
		{
			const auto at = [&](std::size_t a_i) { return a_i < a_text.size() ? static_cast<unsigned char>(a_text[a_i]) : 0u; };
			const auto more = [&](std::size_t a_i) { return (at(a_i) & 0xC0) == 0x80; };
			const auto first = at(0);
			if (a_text.empty()) {
				return 0;
			}
			if (first < 0x80) {
				return 1;
			}
			if (first >= 0xC2 && first <= 0xDF) {
				return more(1) ? 2 : 0;
			}
			if (first >= 0xE0 && first <= 0xEF) {
				const auto second = at(1);
				const bool good = more(1) && more(2) && !(first == 0xE0 && second < 0xA0) && !(first == 0xED && second > 0x9F);
				return good ? 3 : 0;
			}
			if (first >= 0xF0 && first <= 0xF4) {
				const auto second = at(1);
				const bool good = more(1) && more(2) && more(3) && !(first == 0xF0 && second < 0x90) && !(first == 0xF4 && second > 0x8F);
				return good ? 4 : 0;
			}
			return 0;
		}

		constexpr std::string_view REPLACEMENT = "\xEF\xBF\xBD";  // U+FFFD

		// a_text character by character, whatever is no UTF-8 as U+FFFD: a DLL's name comes in Windows' own code page.
		template <class Each>
		void ForEachCharacter(std::string_view a_text, Each&& a_each)
		{
			while (!a_text.empty()) {
				const auto size = CharacterAt(a_text);
				a_each(size == 0 ? REPLACEMENT : a_text.substr(0, size));
				a_text.remove_prefix((std::max)(size, std::size_t{ 1 }));
			}
		}

		// A module's or a file's name without any folder before it. Ours have none; a file from elsewhere could.
		std::string_view Leaf(std::string_view a_name)
		{
			const auto slash = a_name.find_last_of("/\\");
			return slash == std::string_view::npos ? a_name : a_name.substr(slash + 1);
		}

		// --- JSON: writing ---

		template <class T>
		concept Struct = requires { T::RECORD; };

		void Quote(std::string& a_out, std::string_view a_text)
		{
			a_out += '"';
			ForEachCharacter(a_text, [&](std::string_view a_c) {
				const auto c = static_cast<unsigned char>(a_c[0]);
				if (c == '"' || c == '\\') {
					a_out += '\\';
					a_out += a_c;
				} else if (c < 0x20 || c == 0x7F) {
					a_out += std::format("\\u{:04x}", static_cast<unsigned>(c));
				} else {
					a_out += a_c;
				}
			});
			a_out += '"';
		}

		// The report's own keys and each entry of its lists get a line each: small enough to search, and to compare by line.
		class Writer
		{
		public:
			std::string out;

			void Put(const std::string& a_value) { Quote(out, a_value); }
			void Put(const Hex& a_value) { out += std::format("\"{:08X}\"", a_value.value); }
			void Put(bool a_value) { out += a_value ? "true" : "false"; }

			template <std::integral T>
			void Put(T a_value)
			{
				out += std::to_string(a_value);
			}

			// JSON has no infinity.
			void Put(double a_value) { out += std::format("{}", std::isfinite(a_value) ? a_value : 0.0); }

			template <class T>
			void Put(const std::vector<T>& a_list)
			{
				out += '[';
				++depth;
				bool first = true;
				for (const auto& item : a_list) {
					Next(first, 2);
					Put(item);
				}
				--depth;
				if (!first && depth < 2) {
					Break();
				}
				out += ']';
			}

			template <Struct T>
			void Put(const T& a_struct)
			{
				out += '{';
				++depth;
				bool first = true;
				if (depth == 1) {
					Key("kind", first);
					Quote(out, KIND);
					Key("format", first);
					Put(FORMAT);
				}
				T::Fields(a_struct, [&](std::string_view a_key, const auto& a_value) {
					if constexpr (requires { a_value.has_value(); }) {
						if (a_value) {
							Key(a_key, first);
							Put(*a_value);
						}
					} else {
						Key(a_key, first);
						Put(a_value);
					}
				});
				--depth;
				if (!first && depth < 1) {
					Break();
				}
				out += '}';
			}

		private:
			std::size_t depth = 0;

			void Break()
			{
				out += '\n';
				out.append(depth, '\t');
			}

			// Before an entry: a comma but for the first, and a new line while no deeper than a_lines.
			void Next(bool& a_first, std::size_t a_lines)
			{
				if (!a_first) {
					out += ',';
				}
				if (depth <= a_lines) {
					Break();
				} else if (!a_first) {
					out += ' ';
				}
				a_first = false;
			}

			void Key(std::string_view a_key, bool& a_first)
			{
				Next(a_first, 1);
				Quote(out, a_key);
				out += ": ";
			}
		};

		// --- JSON: reading ---

		struct Json
		{
			enum class Kind : std::uint8_t
			{
				kNull,
				kBool,
				kNumber,
				kString,
				kArray,
				kObject,
			};

			Kind                     kind = Kind::kNull;
			bool                     truth = false;
			std::string              text;   // a string's characters; a number as it is written
			std::vector<std::string> keys;   // an object's, in step with items
			std::vector<Json>        items;  // an array's, an object's values

			[[nodiscard]] const Json* Find(std::string_view a_key) const
			{
				const auto at = std::ranges::find(keys, a_key);
				return kind == Kind::kObject && at != keys.end() ? &items[static_cast<std::size_t>(at - keys.begin())] : nullptr;
			}
		};

		// Strict JSON (RFC 8259), UTF-8 only: no comments, no trailing commas, no key twice, nothing after the value. The file is
		// anybody's, so its size, depth and number of values have limits, far above any report's.
		class Parser
		{
		public:
			static constexpr std::size_t MAX_SIZE = std::size_t{ 16 } << 20;
			static constexpr std::size_t MAX_DEPTH = 16;
			static constexpr std::size_t MAX_VALUES = 1'000'000;

			explicit Parser(std::string_view a_text) :
				text(a_text)
			{}

			std::optional<Json> Read(std::string& a_error)
			{
				if (text.size() > MAX_SIZE) {
					a_error = std::format("larger than {} MB", MAX_SIZE >> 20);
					return std::nullopt;
				}
				if (text.starts_with("\xEF\xBB\xBF")) {
					at = 3;  // Notepad's byte order mark
				}
				Json value;
				if (Value(value, 0)) {
					Space();
					if (at == text.size()) {
						return value;
					}
					Fail("more after the end");
				}
				a_error = std::format("line {}: {}", 1 + std::ranges::count(text.substr(0, at), '\n'), why);
				return std::nullopt;
			}

		private:
			std::string_view text;
			std::size_t      at = 0;
			std::size_t      values = 0;
			std::string_view why;

			bool Fail(std::string_view a_why)
			{
				if (why.empty()) {
					why = a_why;
				}
				return false;
			}

			[[nodiscard]] char Peek() const { return at < text.size() ? text[at] : '\0'; }
			[[nodiscard]] bool Digit() const { return Peek() >= '0' && Peek() <= '9'; }

			void Space()
			{
				while (at < text.size() && (text[at] == ' ' || text[at] == '\t' || text[at] == '\r' || text[at] == '\n')) {
					++at;
				}
			}

			bool Take(char a_c)
			{
				if (at < text.size() && text[at] == a_c) {
					++at;
					return true;
				}
				return false;
			}

			bool Word(std::string_view a_word)
			{
				if (!text.substr(at).starts_with(a_word)) {
					return Fail("not a value");
				}
				at += a_word.size();
				return true;
			}

			bool Value(Json& a_out, std::size_t a_depth)
			{
				if (++values > MAX_VALUES) {
					return Fail("too many values");
				}
				if (a_depth > MAX_DEPTH) {
					return Fail("nested too deep");
				}
				Space();
				switch (Peek()) {
				case '{':
					return Object(a_out, a_depth);
				case '[':
					return Array(a_out, a_depth);
				case '"':
					a_out.kind = Json::Kind::kString;
					return String(a_out.text);
				case 't':
				case 'f':
					a_out.kind = Json::Kind::kBool;
					a_out.truth = Peek() == 't';
					return Word(a_out.truth ? "true" : "false");
				case 'n':
					return Word("null");
				default:
					return Number(a_out);
				}
			}

			bool Object(Json& a_out, std::size_t a_depth)
			{
				a_out.kind = Json::Kind::kObject;
				++at;
				Space();
				if (Take('}')) {
					return true;
				}
				do {
					Space();
					std::string key;
					if (Peek() != '"') {
						return Fail("no key in quotes");
					}
					if (!String(key)) {
						return false;
					}
					// Ours have 25 at most: a search through them does, and more is no report.
					if (a_out.keys.size() == 256) {
						return Fail("too many keys");
					}
					if (std::ranges::find(a_out.keys, key) != a_out.keys.end()) {
						return Fail("a key twice");
					}
					Space();
					if (!Take(':')) {
						return Fail("no : after a key");
					}
					a_out.keys.push_back(std::move(key));
					if (!Value(a_out.items.emplace_back(), a_depth + 1)) {
						return false;
					}
					Space();
				} while (Take(','));
				return Take('}') || Fail("an object that doesn't end");
			}

			bool Array(Json& a_out, std::size_t a_depth)
			{
				a_out.kind = Json::Kind::kArray;
				++at;
				Space();
				if (Take(']')) {
					return true;
				}
				do {
					if (!Value(a_out.items.emplace_back(), a_depth + 1)) {
						return false;
					}
					Space();
				} while (Take(','));
				return Take(']') || Fail("a list that doesn't end");
			}

			bool Number(Json& a_out)
			{
				a_out.kind = Json::Kind::kNumber;
				const auto start = at;
				Take('-');
				if (!Digit()) {
					return Fail("not a value");
				}
				if (!Take('0')) {
					Digits();
				}
				if (Take('.') && !Digits()) {
					return Fail("a number with nothing after its point");
				}
				if (Take('e') || Take('E')) {
					if (!Take('+')) {
						Take('-');
					}
					if (!Digits()) {
						return Fail("a number with an empty exponent");
					}
				}
				a_out.text = text.substr(start, at - start);
				return true;
			}

			bool Digits()
			{
				const auto start = at;
				while (Digit()) {
					++at;
				}
				return at != start;
			}

			bool Unit(std::uint32_t& a_out)
			{
				const auto digits = text.substr(at, 4);
				const auto end = digits.data() + digits.size();
				if (digits.size() != 4 || std::from_chars(digits.data(), end, a_out, 16).ptr != end || digits[0] == '-') {
					return Fail("a \\u without four hex digits");
				}
				at += 4;
				return true;
			}

			bool String(std::string& a_out)
			{
				++at;
				while (at < text.size()) {
					const auto c = static_cast<unsigned char>(text[at]);
					if (c == '"') {
						++at;
						return true;
					}
					if (c < 0x20) {
						return Fail("a control character in a string");
					}
					if (c != '\\') {
						const auto size = CharacterAt(text.substr(at));
						if (size == 0) {
							return Fail("not UTF-8");
						}
						a_out += text.substr(at, size);
						at += size;
						continue;
					}
					++at;
					if (!Escape(a_out)) {
						return false;
					}
				}
				return Fail("a string that doesn't end");
			}

			bool Escape(std::string& a_out)
			{
				constexpr std::string_view FROM = "\"\\/bfnrt";
				constexpr std::string_view TO = "\"\\/\b\f\n\r\t";
				const auto                 c = Peek();
				if (at < text.size()) {
					++at;
				}
				if (const auto i = c == '\0' ? std::string_view::npos : FROM.find(c); i != std::string_view::npos) {
					a_out += TO[i];
					return true;
				}
				if (c != 'u') {
					return Fail("an unknown \\ in a string");
				}
				std::uint32_t code = 0;
				if (!Unit(code)) {
					return false;
				}
				if (code >= 0xD800 && code <= 0xDFFF) {
					std::uint32_t low = 0;
					if (code > 0xDBFF || !Take('\\') || !Take('u') || !Unit(low) || low < 0xDC00 || low > 0xDFFF) {
						return Fail("half a surrogate pair");
					}
					code = 0x10000 + ((code - 0xD800) << 10) + (low - 0xDC00);
				}
				const auto put = [&](std::uint32_t a_byte) { a_out += static_cast<char>(static_cast<unsigned char>(a_byte)); };
				if (code < 0x80) {
					put(code);
				} else if (code < 0x800) {
					put(0xC0 | code >> 6);
					put(0x80 | (code & 0x3F));
				} else if (code < 0x10000) {
					put(0xE0 | code >> 12);
					put(0x80 | (code >> 6 & 0x3F));
					put(0x80 | (code & 0x3F));
				} else {
					put(0xF0 | code >> 18);
					put(0x80 | (code >> 12 & 0x3F));
					put(0x80 | (code >> 6 & 0x3F));
					put(0x80 | (code & 0x3F));
				}
				return true;
			}
		};

		// A number as the parser took it, as a double. No strtod: that one goes by the locale the game or a plugin set, which may
		// have a decimal comma. Good to the last digits, which is all a figure on a page needs.
		double ToDouble(std::string_view a_number)
		{
			const bool minus = a_number.starts_with('-');
			double     value = 0;
			int        shift = 0;
			bool       point = false;
			for (std::size_t i = minus ? 1 : 0; i < a_number.size(); ++i) {
				const auto c = a_number[i];
				if (c == '.') {
					point = true;
				} else if (c == 'e' || c == 'E') {
					auto rest = a_number.substr(i + 1);
					if (rest.starts_with('+')) {
						rest.remove_prefix(1);
					}
					int exponent = 0;
					if (std::from_chars(rest.data(), rest.data() + rest.size(), exponent).ec != std::errc{}) {
						exponent = rest.starts_with('-') ? -100'000 : 100'000;
					}
					shift += std::clamp(exponent, -100'000, 100'000);
					break;
				} else {
					value = value * 10 + (c - '0');
					shift -= point ? 1 : 0;
				}
			}
			if (value != 0) {
				value = shift < 0 ? value / std::pow(10.0, -shift) : value * std::pow(10.0, shift);
			}
			return minus ? -value : value;
		}

		// The struct a Json holds. The first thing wrong stops it and is named by its keys (`probes[3].calls`).
		class Reader
		{
		public:
			std::string error;

			template <Struct T>
			bool Get(const Json& a_json, T& a_out, const std::string& a_path)
			{
				if (a_json.kind != Json::Kind::kObject) {
					return Wrong(a_path);
				}
				T::Fields(a_out, [&](std::string_view a_key, auto& a_value) {
					if (!error.empty()) {
						return;
					}
					const auto path = a_path.empty() ? std::string{ a_key } : std::format("{}.{}", a_path, a_key);
					const auto field = a_json.Find(a_key);
					if constexpr (requires { a_value.has_value(); }) {
						if (field) {
							Get(*field, a_value.emplace(), path);
						}
					} else if (!field) {
						error = std::format("no {}", path);
					} else {
						Get(*field, a_value, path);
					}
				});
				return error.empty();
			}

			template <class T>
			bool Get(const Json& a_json, std::vector<T>& a_out, const std::string& a_path)
			{
				if (a_json.kind != Json::Kind::kArray) {
					return Wrong(a_path);
				}
				a_out.reserve(a_json.items.size());
				for (const auto& item : a_json.items) {
					const auto path = std::format("{}[{}]", a_path, a_out.size());
					if (!Get(item, a_out.emplace_back(), path)) {
						return false;
					}
				}
				return true;
			}

			template <std::integral T>
			bool Get(const Json& a_json, T& a_out, const std::string& a_path)
			{
				const auto end = a_json.text.data() + a_json.text.size();
				const auto read = a_json.kind == Json::Kind::kNumber ? std::from_chars(a_json.text.data(), end, a_out) : std::from_chars_result{ nullptr, std::errc::invalid_argument };
				return (read.ec == std::errc{} && read.ptr == end) || Wrong(a_path);
			}

			bool Get(const Json& a_json, bool& a_out, const std::string& a_path)
			{
				a_out = a_json.truth;
				return a_json.kind == Json::Kind::kBool || Wrong(a_path);
			}

			bool Get(const Json& a_json, double& a_out, const std::string& a_path)
			{
				a_out = a_json.kind == Json::Kind::kNumber ? ToDouble(a_json.text) : 0;
				return (a_json.kind == Json::Kind::kNumber && std::isfinite(a_out)) || Wrong(a_path);
			}

			bool Get(const Json& a_json, std::string& a_out, const std::string& a_path)
			{
				a_out = a_json.text;
				return a_json.kind == Json::Kind::kString || Wrong(a_path);
			}

			bool Get(const Json& a_json, Hex& a_out, const std::string& a_path)
			{
				const auto end = a_json.text.data() + a_json.text.size();
				const bool good = a_json.kind == Json::Kind::kString && a_json.text.size() == 8 && std::from_chars(a_json.text.data(), end, a_out.value, 16).ptr == end;
				return good || Wrong(a_path);
			}

		private:
			bool Wrong(const std::string& a_path)
			{
				if (error.empty()) {
					error = std::format("{} is not what it should be", a_path.empty() ? "the file" : a_path);
				}
				return false;
			}
		};

		// --- gathering ---

		// Each probe's rows by thread and by caller, the busiest first.
		struct Tally
		{
			std::map<std::uint32_t, ThreadRows>     threads;
			std::map<std::uint64_t, std::uint64_t>  callers;  // by address
			std::uint64_t                           rows = 0;
			bool                                    returns = false;  // has a return's row: a wrap, or timed
		};

		template <class T>
		void KeepMost(std::vector<T>& a_list)
		{
			std::ranges::stable_sort(a_list, std::ranges::greater{}, &T::rows);
			if (a_list.size() > MOST) {
				a_list.resize(MOST);
			}
		}

		void Widen(std::optional<std::uint32_t>& a_first, std::optional<std::uint32_t>& a_last, std::uint32_t a_from, std::uint32_t a_to)
		{
			a_first = (std::min)(a_first.value_or(a_from), a_from);
			a_last = (std::max)(a_last.value_or(a_to), a_to);
		}
	}

	std::uint64_t Data::Frames() const
	{
		return firstFrame && lastFrame && *lastFrame >= *firstFrame ? std::uint64_t{ *lastFrame } - *firstFrame + 1 : 0;
	}

	std::optional<double> Data::FramesPerSecond() const
	{
		if (!rowsFirstFrame || !rowsLastFrame || *rowsLastFrame <= *rowsFirstFrame || rowsUs == 0) {
			return std::nullopt;
		}
		return static_cast<double>(*rowsLastFrame - *rowsFirstFrame) * 1e6 / static_cast<double>(rowsUs);
	}

	std::optional<double> Data::PerFrame(std::uint64_t a_count) const
	{
		const auto frames = Frames();
		return frames != 0 ? std::optional{ static_cast<double>(a_count) / static_cast<double>(frames) } : std::nullopt;
	}

	std::optional<double> Data::PerSecond(std::uint64_t a_count) const
	{
		const auto rate = FramesPerSecond();
		if (!rate || static_cast<double>(*rowsLastFrame - *rowsFirstFrame) + 1 < 0.95 * static_cast<double>(Frames())) {
			return std::nullopt;
		}
		const auto each = PerFrame(a_count);
		return each ? std::optional{ *each * *rate } : std::nullopt;
	}

	Data Gather(Core& a_core, std::string a_written)
	{
		auto&       recorder = a_core.GetRecorder();
		const auto  taken = recorder.Take();
		const auto& modules = a_core.Modules();
		const auto  perMicrosecond = a_core.TicksPerMicrosecond();

		Data out{ .written = std::move(a_written), .game = std::string{ Game::NAME }, .version = std::string{ Game::VERSION }, .filter = recorder.filter.Describe(),
			.recording = recorder.on.load() != 0 };
		out.rows = taken.rows.size();
		out.capacity = recorder.GetRing() ? recorder.GetRing()->Capacity() : 0;
		out.dropped = taken.evidence.dropped;
		out.lost = taken.evidence.lost;

		std::vector<Tally> tallies(a_core.Probed());
		std::uint64_t      begin = 0, end = 0;  // the earliest and the latest time: the rows are in the order they were claimed, not quite the clock's
		for (const auto& row : taken.rows) {
			Widen(out.rowsFirstFrame, out.rowsLastFrame, row.frame, row.frame);
			if (row.time != 0) {
				begin = begin == 0 ? row.time : (std::min)(begin, row.time);
				end = (std::max)(end, row.time);
			}
			if (row.probe < tallies.size()) {
				auto& tally = tallies[row.probe];
				++tally.rows;
				tally.returns = tally.returns || Threads::IsReturn(row);
				auto& thread = tally.threads[row.thread];
				thread = { .thread = row.thread, .main = row.main, .rows = thread.rows + 1 };
				if (row.caller != 0) {
					++tally.callers[row.caller];
				}
			}
		}
		const auto microseconds = [&](std::uint64_t a_time) {
			return a_time == 0 || perMicrosecond <= 0 ? 0 : static_cast<std::uint64_t>(static_cast<double>(a_time - begin) / perMicrosecond);
		};
		out.rowsUs = microseconds(end);

		for (std::size_t i = 0; i < a_core.Probed(); ++i) {
			const auto stats = recorder.Read(i);
			const auto state = a_core.StateOf(i);
			if (state == "off" && stats.calls == 0) {
				continue;
			}
			const auto  known = i < Probes::COUNT ? &Probes::PROBES[i] : nullptr;
			const auto& tally = tallies[i];
			Probe       probe{ .name = std::string{ a_core.NameOf(i) }, .kind = std::string{ Probes::KindName(known ? known->kind : Probes::Kind::kEntry) }, .where = a_core.WhereOf(i),
				      .state = state };
			probe.both = tally.returns || (known && (known->kind == Probes::Kind::kWrap || (known->kind == Probes::Kind::kMark && known->mark == MarkId::kFrame)));
			probe.form = known && known->tag.from != Probes::From::kNone && known->tag.as == Probes::As::kForm;
			probe.calls = stats.calls;
			probe.main = stats.main;
			probe.other = stats.other;
			probe.filtered = stats.filtered;
			if (stats.first != NO_FRAME) {
				probe.firstFrame = stats.first;
				probe.lastFrame = stats.last;
				Widen(out.firstFrame, out.lastFrame, (std::min)(stats.first, stats.last), (std::max)(stats.first, stats.last));
			}
			probe.threads = static_cast<std::uint32_t>(stats.threads);
			probe.moreThreads = stats.moreThreads;
			probe.rows = tally.rows;
			for (const auto& [id, thread] : tally.threads) {
				probe.byThread.push_back(thread);
			}
			KeepMost(probe.byThread);
			for (const auto& [address, rows] : tally.callers) {
				probe.byCaller.push_back({ modules.Describe(address), rows });
			}
			probe.callers = tally.callers.size();
			KeepMost(probe.byCaller);
			out.probes.push_back(std::move(probe));
		}

		for (const auto& row : std::span{ taken.rows }.last((std::min)(taken.rows.size(), LAST_ROWS))) {
			out.last.push_back({ .seq = row.seq, .frame = row.frame, .us = microseconds(row.time), .probe = std::string{ a_core.NameOf(row.probe) }, .thread = row.thread, .main = row.main,
				.tag = { row.tag }, .extra = row.extra, .caller = modules.Describe(row.caller) });
		}
		return out;
	}

	std::string ToJson(const Data& a_data)
	{
		Writer writer;
		writer.Put(a_data);
		writer.out += '\n';
		return std::move(writer.out);
	}

	std::optional<Data> FromJson(std::string_view a_text, std::string& a_error)
	{
		const auto json = Parser{ a_text }.Read(a_error);
		if (!json) {
			return std::nullopt;
		}
		const auto kind = json->Find("kind");
		if (!kind || kind->kind != Json::Kind::kString || kind->text != KIND) {
			a_error = "not a report of enginetrace's";
			return std::nullopt;
		}
		Reader        reader;
		std::uint32_t format = 0;
		const auto    said = json->Find("format");
		if (!said || !reader.Get(*said, format, "format")) {
			a_error = "no format number";
			return std::nullopt;
		}
		if (format != FORMAT) {
			a_error = std::format("a report of format {}, and this plugin reads format {}", format, FORMAT);
			return std::nullopt;
		}
		Data out;
		if (!reader.Get(*json, out, {})) {
			a_error = reader.error;
			return std::nullopt;
		}
		return out;
	}

	// --- beside an earlier recording ---

	namespace
	{
		// How far a now-figure is from its earlier one, as a power of e either way: twice and half are as far.
		double Distance(double a_now, double a_before)
		{
			if (a_now <= 0 && a_before <= 0) {
				return 0;
			}
			return a_now > 0 && a_before > 0 ? std::abs(std::log(a_now / a_before)) : std::numeric_limits<double>::infinity();
		}

		std::optional<double> OffMain(const Probe& a_probe)
		{
			return a_probe.calls != 0 ? std::optional{ 100.0 * static_cast<double>(a_probe.other) / static_cast<double>(a_probe.calls) } : std::nullopt;
		}

		const Time* TimeOf(const Data& a_data, std::string_view a_probe)
		{
			if (!a_data.times) {
				return nullptr;
			}
			const auto at = std::ranges::find(*a_data.times, a_probe, &Time::probe);
			return at != a_data.times->end() ? &*at : nullptr;
		}

		template <class T>
		std::optional<double> CountOf(const std::optional<std::vector<T>>& a_list)
		{
			return a_list ? std::optional{ static_cast<double>(a_list->size()) } : std::nullopt;
		}
	}

	Comparison Compare(const Data& a_now, const Data& a_before, std::string_view a_file)
	{
		Comparison out{ .file = std::string{ Leaf(a_file) }, .written = a_before.written, .game = a_before.game, .version = a_before.version, .filter = a_before.filter };

		const auto add = [](std::vector<Figure>& a_to, std::string_view a_name, std::optional<double> a_n, std::optional<double> a_b) {
			if (a_n || a_b) {
				a_to.push_back({ std::string{ a_name }, a_n, a_b });
			}
		};
		const auto number = [](std::uint64_t a_value) { return std::optional{ static_cast<double>(a_value) }; };
		add(out.figures, "frames counted", number(a_now.Frames()), number(a_before.Frames()));
		add(out.figures, "frames a second", a_now.FramesPerSecond(), a_before.FramesPerSecond());
		add(out.figures, "rows held", number(a_now.rows), number(a_before.rows));
		add(out.figures, "rows written over", number(a_now.dropped), number(a_before.dropped));
		add(out.figures, "rows lost", number(a_now.lost), number(a_before.lost));
		add(out.figures, "hooks", CountOf(a_now.hooks), CountOf(a_before.hooks));
		add(out.figures, "thread flags", CountOf(a_now.flags), CountOf(a_before.flags));

		struct Ranked
		{
			Difference difference;
			double     distance = 0;
		};
		std::vector<Ranked> ranked;
		std::vector<bool>   met(a_before.probes.size(), false);
		for (const auto& now : a_now.probes) {
			if (!now.Measured()) {
				continue;
			}
			std::size_t i = 0;
			while (i < met.size() && (met[i] || a_before.probes[i].name != now.name || !a_before.probes[i].Measured())) {
				++i;
			}
			if (i == met.size()) {
				out.onlyNow.push_back(now.name);
				continue;
			}
			met[i] = true;
			const auto& before = a_before.probes[i];
			const auto  rateNow = a_now.PerFrame(now.calls).value_or(0);
			const auto  rateBefore = a_before.PerFrame(before.calls).value_or(0);

			Ranked      one{ .difference = { .name = now.name, .few = now.calls < FEW && before.calls < FEW }, .distance = Distance(rateNow, rateBefore) };
			auto&       figures = one.difference.figures;
			if (rateNow > 0 && rateBefore > 0) {
				one.difference.times = rateNow / rateBefore;
			}
			add(figures, "calls a frame", rateNow, rateBefore);
			const auto timeNow = TimeOf(a_now, now.name), timeBefore = TimeOf(a_before, before.name);
			if (timeNow && timeBefore) {
				add(figures, "average us", timeNow->averageUs, timeBefore->averageUs);
				add(figures, "worst us", timeNow->worstUs, timeBefore->worstUs);
				one.distance = (std::max)(one.distance, Distance(timeNow->averageUs, timeBefore->averageUs));
			}
			add(figures, "calls a second", a_now.PerSecond(now.calls), a_before.PerSecond(before.calls));
			add(figures, "calls", number(now.calls), number(before.calls));
			add(figures, "% off the main thread", OffMain(now), OffMain(before));
			add(figures, "threads", number(now.threads), number(before.threads));
			if (now.rows != 0 && before.rows != 0) {
				add(figures, "callers", number(now.callers), number(before.callers));
			}
			ranked.push_back(std::move(one));
		}
		for (std::size_t i = 0; i < met.size(); ++i) {
			if (!met[i] && a_before.probes[i].Measured()) {
				out.onlyBefore.push_back(a_before.probes[i].name);
			}
		}
		std::ranges::stable_sort(ranked, [](const Ranked& a_a, const Ranked& a_b) {
			return a_a.difference.few != a_b.difference.few ? a_b.difference.few : a_a.distance > a_b.distance;
		});
		for (auto& one : ranked) {
			out.probes.push_back(std::move(one.difference));
		}
		return out;
	}

	// --- the page ---

	namespace
	{
		constexpr std::string_view STYLE = R"(
:root { color-scheme: light dark; --ink: #1d1d1b; --dim: #62605a; --paper: #fbfaf7; --line: #dcd9d0; --shade: #f1efe8; --mark: #8a3b12; }
@media (prefers-color-scheme: dark) { :root { --ink: #e9e6de; --dim: #a5a198; --paper: #1b1a18; --line: #3b3934; --shade: #262421; --mark: #f0a37a; } }
* { box-sizing: border-box; }
body { margin: 0 auto; padding: 1.5rem 1rem 4rem; max-width: 72rem; font: 1rem/1.5 system-ui, "Segoe UI", sans-serif; color: var(--ink); background: var(--paper); }
h1 { font-size: 1.5rem; line-height: 1.25; margin: 0 0 .25rem; }
h2 { font-size: 1.15rem; margin: 2.5rem 0 .5rem; }
p { margin: .5rem 0; max-width: 46rem; }
.dim, small { color: var(--dim); }
small { font-size: .85em; white-space: nowrap; }
.mark { color: var(--mark); font-weight: 600; }
dl { display: grid; grid-template-columns: max-content 1fr; gap: .25rem 1.25rem; margin: 1rem 0; }
dt { color: var(--dim); }
dd { margin: 0; overflow-wrap: anywhere; }
.wide { overflow-x: auto; border: 1px solid var(--line); border-radius: 6px; margin: .75rem 0; }
table { border-collapse: collapse; width: 100%; font-size: .9rem; font-variant-numeric: tabular-nums; }
th, td { padding: .35rem .7rem; text-align: left; vertical-align: top; border-top: 1px solid var(--line); }
thead th { border-top: 0; background: var(--shade); font-weight: 600; white-space: nowrap; }
.n { text-align: right; white-space: nowrap; }
.code { font-family: ui-monospace, Consolas, monospace; font-size: .92em; overflow-wrap: anywhere; }
td .code { overflow-wrap: normal; white-space: nowrap; }
details { border-top: 1px solid var(--line); padding: .5rem 0; }
summary { cursor: pointer; overflow-wrap: anywhere; }
@media (max-width: 36rem) { dl { grid-template-columns: 1fr; gap: 0; } dd { margin-bottom: .5rem; } }
)";

		// Text of the game's or a file's, made plain text of the page: nothing in it can be a tag, an entity or a quote's end.
		std::string Safe(std::string_view a_text)
		{
			std::string out;
			ForEachCharacter(a_text, [&](std::string_view a_c) {
				const auto c = static_cast<unsigned char>(a_c[0]);
				switch (c) {
				case '&':
					out += "&amp;";
					break;
				case '<':
					out += "&lt;";
					break;
				case '>':
					out += "&gt;";
					break;
				case '"':
					out += "&quot;";
					break;
				case '\'':
					out += "&#39;";
					break;
				default:
					out += c < 0x20 || c == 0x7F ? REPLACEMENT : a_c;
				}
			});
			return out;
		}

		// 1234567 as 1,234,567.
		std::string Count(std::uint64_t a_value)
		{
			auto out = std::to_string(a_value);
			for (auto i = static_cast<std::ptrdiff_t>(out.size()) - 3; i > 0; i -= 3) {
				out.insert(static_cast<std::size_t>(i), 1, ',');
			}
			return out;
		}

		std::string Some(std::uint64_t a_value, std::string_view a_one, std::string_view a_more) { return std::format("{} {}", Count(a_value), a_value == 1 ? a_one : a_more); }

		// A figure with the digits that matter: 1,234, 12.3, 0.0123.
		std::string Number(double a_value)
		{
			if (a_value < 0) {
				return "-" + Number(-a_value);
			}
			if (a_value >= 1e15) {
				return std::format("{:.3e}", a_value);
			}
			if (a_value >= 100 || a_value == std::floor(a_value)) {
				return Count(static_cast<std::uint64_t>(std::llround(a_value)));
			}
			if (a_value >= 1) {
				return std::format("{:.1f}", a_value);
			}
			return a_value >= 0.0001 ? std::format("{:.2g}", a_value) : "under 0.0001";
		}

		std::string Frames(std::optional<std::uint32_t> a_first, std::optional<std::uint32_t> a_last)
		{
			return !a_first || !a_last ? std::string{ "none" } : *a_first == *a_last ? std::to_string(*a_first) : std::format("{} to {}", *a_first, *a_last);
		}

		std::string OrNone(const auto& a_value) { return a_value ? std::to_string(*a_value) : std::string{}; }

		std::string Code(std::string_view a_text) { return std::format("<span class=\"code\">{}</span>", Safe(a_text)); }

		// A table's cells are HTML already: Safe, Code or a number of ours.
		class Table
		{
		public:
			// A name that begins with # is a column of numbers.
			explicit Table(std::initializer_list<std::string_view> a_columns)
			{
				for (const auto column : a_columns) {
					Column(column);
				}
			}

			void Column(std::string_view a_name)
			{
				const bool number = a_name.starts_with('#');
				numbers.push_back(number);
				head += std::format("<th{}>{}</th>", number ? " class=\"n\"" : "", Safe(number ? a_name.substr(1) : a_name));
			}

			void Row(std::span<const std::string> a_cells)
			{
				body += "<tr>";
				for (std::size_t i = 0; i < a_cells.size(); ++i) {
					body += std::format("<td{}>{}</td>", i < numbers.size() && numbers[i] ? " class=\"n\"" : "", a_cells[i]);
				}
				body += "</tr>\n";
			}

			void Row(std::initializer_list<std::string> a_cells) { Row(std::span{ a_cells.begin(), a_cells.size() }); }

			[[nodiscard]] std::string Html() const
			{
				return std::format("<div class=\"wide\"><table>\n<thead><tr>{}</tr></thead>\n<tbody>\n{}</tbody>\n</table></div>\n", head, body);
			}

		private:
			std::vector<bool> numbers;
			std::string       head;
			std::string       body;
		};

		std::string Fact(std::string_view a_name, std::string_view a_html) { return std::format("<dt>{}</dt><dd>{}</dd>\n", Safe(a_name), a_html); }

		// What the rows can't say, in words: the counts are whole either way.
		std::string Missing(const Data& a_data)
		{
			std::string out;
			if (a_data.dropped != 0) {
				out += std::format("<p class=\"mark\">{} written over: the recorder keeps the newest {} only.</p>\n", Some(a_data.dropped, "older row was", "older rows were"),
					Count(a_data.capacity));
			}
			if (a_data.lost != 0) {
				out += std::format("<p class=\"mark\">{} lost: calls that came at the same moment as others and could not be written down.</p>\n",
					Some(a_data.lost, "row was", "rows were"));
			}
			if (!out.empty()) {
				out += "<p>The number of calls is complete all the same. What this page takes from the rows is not: the callers, the rows of each thread and the last calls.</p>\n";
			}
			return out;
		}

		std::string Head(const Data& a_data)
		{
			auto out = std::format("<h1>What {} ran</h1>\n<p class=\"dim\">Recorded by {} in {} {}. Written {}.</p>\n<dl>\n", Safe(a_data.game), Safe(RECEIVER), Safe(a_data.game),
				Safe(a_data.version), Safe(a_data.written));
			out += Fact("Frames", a_data.Frames() == 0 ? "none: no call was recorded" : std::format("{} <small>({})</small>", Count(a_data.Frames()), Frames(a_data.firstFrame, a_data.lastFrame)));
			if (a_data.rowsUs != 0) {
				const auto rate = a_data.FramesPerSecond();
				out += Fact("Time", std::format("{} seconds in the rows held{}", Number(static_cast<double>(a_data.rowsUs) / 1e6),
										rate ? std::format(", about {} frames a second", std::llround(*rate)) : std::string{}));
			}
			out += Fact("Rows", std::format("{} held, {} written over, {} lost", Count(a_data.rows), Count(a_data.dropped), Count(a_data.lost)));
			out += Fact("Actors", a_data.filter == "all" ? std::string{ "all" } : a_data.filter == "players" ? "the players only" : std::format("only {}", Code(a_data.filter)));
			out += "</dl>\n";
			out += Missing(a_data);
			if (a_data.recording) {
				out += "<p>Recording was still on, so the figures may be a few calls apart from each other.</p>\n";
			}
			return out;
		}

		std::string Names(std::string_view a_title, std::span<const std::string> a_names)
		{
			if (a_names.empty()) {
				return {};
			}
			auto out = std::format("<p>{}: ", a_title);
			for (std::size_t i = 0; i < a_names.size(); ++i) {
				out += (i == 0 ? "" : ", ") + Code(a_names[i]);
			}
			return out + ".</p>\n";
		}

		std::string Beside(const std::optional<double>& a_now, const std::optional<double>& a_before)
		{
			return std::format("{} <small>was {}</small>", a_now ? Number(*a_now) : "?", a_before ? Number(*a_before) : "?");
		}

		const Figure* Find(std::span<const Figure> a_figures, std::string_view a_name)
		{
			const auto at = std::ranges::find(a_figures, a_name, &Figure::name);
			return at != a_figures.end() ? &*at : nullptr;
		}

		// Compare's figures of a probe, in the table's order.
		constexpr std::array<std::string_view, 8> COLUMNS{ "calls a frame", "average us", "worst us", "calls a second", "calls", "% off the main thread", "threads", "callers" };

		std::string Change(const Difference& a_difference)
		{
			if (a_difference.times) {
				return std::format("{} times", *a_difference.times >= 0.01 && *a_difference.times < 100 ? std::format("{:.2f}", *a_difference.times) : Number(*a_difference.times));
			}
			const auto rate = Find(a_difference.figures, "calls a frame");
			return rate && rate->now.value_or(0) > 0 ? "none before" : rate && rate->before.value_or(0) > 0 ? "none now" : "none in either";
		}

		std::string Compared(const Data& a_data)
		{
			const auto& with = *a_data.comparison;
			auto        out = std::format("<h2>Beside the earlier recording</h2>\n<p>The earlier one is {}, written {} in {} {}.</p>\n", Code(with.file), Safe(with.written), Safe(with.game),
				Safe(with.version));
			if (with.game != a_data.game || with.version != a_data.version) {
				out += "<p class=\"mark\">It is not from the same game and version, so a function of the same name may do something else in it.</p>\n";
			}
			if (with.filter != a_data.filter) {
				out += "<p class=\"mark\">It kept other actors' calls than this one, so the calls of functions about actors can't be set side by side.</p>\n";
			}
			Table whole{ "The whole recording", "#Now", "#Earlier" };
			for (const auto& figure : with.figures) {
				whole.Row({ Safe(figure.name), figure.now ? Number(*figure.now) : "?", figure.before ? Number(*figure.before) : "?" });
			}
			out += whole.Html();
			if (!with.probes.empty()) {
				out += std::format("<p>Change is the calls a frame now, as a multiple of the earlier. The biggest difference comes first, by calls a frame{}. Functions with fewer than {} calls in both come last: chance alone moves those a lot.</p>\n",
					a_data.times ? " or by average time" : "", FEW);
				Table                         table{ "Function", "#Change" };
				std::vector<std::string_view> columns;
				for (const auto column : COLUMNS) {
					if (std::ranges::any_of(with.probes, [&](const Difference& a_difference) { return Find(a_difference.figures, column) != nullptr; })) {
						columns.push_back(column);
						table.Column(std::format("#{}", column));
					}
				}
				for (const auto& difference : with.probes) {
					std::vector<std::string> cells{ Code(difference.name) + (difference.few ? " <small>few calls</small>" : ""), Change(difference) };
					for (const auto column : columns) {
						const auto figure = Find(difference.figures, column);
						cells.push_back(figure ? Beside(figure->now, figure->before) : std::string{});
					}
					table.Row(cells);
				}
				out += table.Html();
			}
			out += Names("Recorded only now", with.onlyNow);
			out += Names("Recorded only in the earlier one", with.onlyBefore);
			return out;
		}

		std::string ThreadName(std::uint32_t a_thread, bool a_main) { return std::format("{}{}", a_thread, a_main ? " <small>main</small>" : ""); }

		std::string Counted(const Data& a_data)
		{
			std::string out = "<h2>The functions</h2>\n";
			if (a_data.probes.empty()) {
				return out + "<p>None was recorded.</p>\n";
			}
			const bool seconds = std::ranges::any_of(a_data.probes, [&](const Probe& a_probe) { return a_data.PerSecond(a_probe.calls).has_value(); });
			Table      table{ "Function", "#Calls", "#A frame" };
			if (seconds) {
				table.Column("#A second");
			}
			for (const auto column : { "#Off the main thread", "#Threads", "Frames" }) {
				table.Column(column);
			}
			bool both = false, filtered = false;
			for (const auto& probe : a_data.probes) {
				both |= probe.both;
				filtered |= probe.filtered != 0;
				const bool               measured = probe.Measured();
				std::vector<std::string> cells{ Code(probe.name) + (probe.both ? " <small>twice a call</small>" : "") +
													(probe.state == "on" ? std::string{} : std::format(" <small>{}</small>", Safe(probe.state))) };
				if (measured) {
					const auto rate = a_data.PerFrame(probe.calls);
					const auto second = a_data.PerSecond(probe.calls);
					const auto off = OffMain(probe);
					cells.push_back(Count(probe.calls) + (probe.filtered != 0 ? std::format(" <small>and {} left out</small>", Count(probe.filtered)) : std::string{}));
					cells.push_back(rate ? Number(*rate) : std::string{});
					if (seconds) {
						cells.push_back(second ? Number(*second) : std::string{});
					}
					cells.push_back(off ? std::format("{}%", Number(*off)) : std::string{});
					cells.push_back(std::format("{}{}", probe.threads, probe.moreThreads ? " or more" : ""));
					cells.push_back(Frames(probe.firstFrame, probe.lastFrame));
				} else {
					cells.resize(seconds ? 7 : 6);
				}
				table.Row(cells);
			}
			out += table.Html();
			if (both) {
				out += "<p class=\"dim\">Twice a call: counted as it begins and again as it ends.</p>\n";
			}
			if (filtered) {
				out += "<p class=\"dim\">Left out: calls for actors that weren't being recorded.</p>\n";
			}
			if (!seconds && a_data.Frames() != 0) {
				out += "<p class=\"dim\">No calls a second: the rows held don't reach over all the frames counted, so the time those took isn't known.</p>\n";
			}
			return out;
		}

		std::string Detail(const Probe& a_probe)
		{
			auto out = std::format("<details><summary>{} <small>{}, {}</small></summary>\n", Code(a_probe.name), Some(a_probe.rows, "row", "rows"),
				a_probe.callers == 0 ? std::string{ "no caller known" } : Some(a_probe.callers, "caller", "callers"));
			out += std::format("<p class=\"dim\">{}, {}</p>\n", Safe(a_probe.kind), Code(a_probe.where));
			Table threads{ "Thread", "#Rows" };
			for (const auto& thread : a_probe.byThread) {
				threads.Row({ ThreadName(thread.thread, thread.main), Count(thread.rows) });
			}
			out += threads.Html();
			if (!a_probe.byCaller.empty()) {
				Table callers{ "Called from", "#Rows" };
				for (const auto& caller : a_probe.byCaller) {
					callers.Row({ Code(caller.from), Count(caller.rows) });
				}
				out += callers.Html();
				if (a_probe.callers > a_probe.byCaller.size()) {
					out += std::format("<p class=\"dim\">And {}.</p>\n", Some(a_probe.callers - a_probe.byCaller.size(), "other place", "other places"));
				}
			}
			return out + "</details>\n";
		}

		std::string Details(const Data& a_data)
		{
			std::string out;
			for (const auto& probe : a_data.probes) {
				if (probe.rows != 0) {
					out += Detail(probe);
				}
			}
			return out.empty() ? out : "<h2>Who called, on which thread</h2>\n<p>From the rows held. A place like <span class=\"code\">+1A2B</span> is in the game itself; one with a DLL's name is in that DLL.</p>\n" + out;
		}

		std::string Rows(const Data& a_data, std::span<const RowLine> a_rows)
		{
			std::map<std::uint32_t, std::string_view> names;
			if (a_data.names) {
				for (const auto& name : *a_data.names) {
					names[name.id.value] = name.name;
				}
			}
			Table table{ "#Frame", "#Milliseconds", "Function", "Thread", "Subject", "#Extra", "Called from" };
			for (const auto& row : a_rows) {
				const auto probe = std::ranges::find(a_data.probes, row.probe, &Probe::name);
				const bool known = probe != a_data.probes.end();
				const auto name = known && probe->form ? names.find(row.tag.value) : names.end();
				table.Row({ std::to_string(row.frame), std::format("{}.{:03}", Count(row.us / 1000), row.us % 1000), Code(row.probe), ThreadName(row.thread, row.main),
					std::format("{}{}", Code(std::format("{:08X}", row.tag.value)), name != names.end() ? " " + Safe(name->second) : std::string{}),
					known && probe->both ? (row.extra == 0 ? "begins" : "ends") : std::to_string(row.extra), Code(row.caller) });
			}
			return table.Html();
		}

		std::string Crashed(const Data& a_data)
		{
			auto out = std::format("<h2>The crash</h2>\n<p class=\"mark\">{}</p>\n", Safe(a_data.crash->what));
			if (!a_data.crash->stack.empty()) {
				Table table{ "Code on the stack" };
				for (const auto& place : a_data.crash->stack) {
					table.Row({ Code(place) });
				}
				out += table.Html();
			}
			return a_data.crash->rows.empty() ? out : out + "<p>The last calls before it:</p>\n" + Rows(a_data, a_data.crash->rows);
		}

		std::string Timed(const Data& a_data)
		{
			Table table{ "Function", "#Calls", "#Average us", "#Worst us", "#In frame", "#Total ms", "#Its own ms", "#Never returned" };
			for (const auto& time : *a_data.times) {
				table.Row({ Code(time.probe), Count(time.calls), Number(time.averageUs), Number(time.worstUs), OrNone(time.worstFrame), Number(time.totalUs / 1000), Number(time.ownUs / 1000),
					Count(time.neverReturned) });
			}
			return "<h2>How long they took</h2>\n<p>A function's own time leaves out the timed functions it called.</p>\n" + table.Html();
		}

		std::string Flagged(const Data& a_data)
		{
			if (a_data.flags->empty()) {
				return "<h2>Threads to look at</h2>\n<p>Nothing unusual in the rows held.</p>\n";
			}
			Table table{ "Function", "What", "#Times", "#First in frame", "Thread", "Called from" };
			for (const auto& flag : *a_data.flags) {
				table.Row({ Code(flag.probe), Safe(flag.what), Count(flag.count), OrNone(flag.frame), OrNone(flag.thread), Code(flag.caller.value_or("")) });
			}
			return "<h2>Threads to look at</h2>\n" + table.Html();
		}

		std::string Hooked(const Data& a_data)
		{
			if (a_data.hooks->empty()) {
				return "<h2>Changed by other DLLs</h2>\n<p>None found.</p>\n";
			}
			Table table{ "DLL", "Function", "Where", "How" };
			for (const auto& hook : *a_data.hooks) {
				table.Row({ Code(hook.by), Code(hook.name), Code(hook.where), Safe(hook.how) });
			}
			return "<h2>Changed by other DLLs</h2>\n<p>A change is no fault: most script extender plugins work this way.</p>\n" + table.Html();
		}

		std::string Named(const Data& a_data)
		{
			Table table{ "Form ID", "Name", "Kind" };
			for (const auto& name : *a_data.names) {
				table.Row({ Code(std::format("{:08X}", name.id.value)), Safe(name.name), Safe(name.kind) });
			}
			return "<h2>Names of the form IDs</h2>\n" + table.Html();
		}
	}

	std::string ToHtml(const Data& a_data)
	{
		// The policy is a second lock on the door: no script, nothing loaded, whatever a later change lets through.
		auto out = std::format("<!DOCTYPE html>\n<html lang=\"en\">\n<head>\n<meta charset=\"utf-8\">\n"
							   "<meta http-equiv=\"Content-Security-Policy\" content=\"default-src 'none'; style-src 'unsafe-inline'\">\n"
							   "<meta name=\"viewport\" content=\"width=device-width, initial-scale=1\">\n<title>What {} ran</title>\n<style>{}</style>\n</head>\n<body>\n",
			Safe(a_data.game), STYLE);
		out += Head(a_data);
		if (a_data.crash) {
			out += Crashed(a_data);
		}
		if (a_data.comparison) {
			out += Compared(a_data);
		}
		out += Counted(a_data);
		if (a_data.times) {
			out += Timed(a_data);
		}
		if (a_data.flags) {
			out += Flagged(a_data);
		}
		if (a_data.hooks) {
			out += Hooked(a_data);
		}
		out += Details(a_data);
		if (!a_data.last.empty()) {
			out += std::format("<h2>The last calls</h2>\n<p>The newest {} of the {} held, oldest first. The subject is the form ID or the pointer the function was called with.</p>\n",
				Some(a_data.last.size(), "row", "rows"), Count(a_data.rows));
			out += Rows(a_data, a_data.last);
		}
		if (a_data.names && !a_data.names->empty()) {
			out += Named(a_data);
		}
		return out + "</body>\n</html>\n";
	}

	// --- the command ---

	namespace
	{
		constexpr std::string_view USAGE = "error: usage: enginetrace report | report compare <earlier .json beside the log>";

		// A file name alone, of a JSON file: never a path, a drive or a stream.
		bool FileName(std::string_view a_name)
		{
			constexpr std::string_view JSON = ".json";
			if (a_name.size() <= JSON.size() || a_name.size() > 200 || a_name.find_first_of("/\\:*?\"<>|") != std::string_view::npos) {
				return false;
			}
			if (std::ranges::any_of(a_name, [](char a_c) { return static_cast<unsigned char>(a_c) < 0x20; })) {
				return false;
			}
			return std::ranges::equal(a_name.substr(a_name.size() - JSON.size()), JSON, [](char a_a, char a_b) { return (a_a >= 'A' && a_a <= 'Z' ? a_a - 'A' + 'a' : a_a) == a_b; });
		}

		std::vector<std::string> Lines(std::string_view a_text)
		{
			std::vector<std::string> out;
			while (!a_text.empty()) {
				const auto end = a_text.find('\n');
				out.emplace_back(a_text.substr(0, end));
				a_text.remove_prefix(end == std::string_view::npos ? a_text.size() : end + 1);
			}
			return out;
		}
	}

	std::string Command(Core& a_core, std::span<const Word> a_words, void (*a_fill)(Core&, Data&))
	{
		std::optional<Data> before;
		std::string         file;
		if (a_words.size() > 1) {
			if (a_words[1].text != "compare" || a_words.size() < 3) {
				return std::string{ USAGE };
			}
			auto rest = a_words[2].rest;  // to the line's end: a name may have spaces in it
			while (rest.ends_with(' ')) {
				rest.remove_suffix(1);
			}
			if (rest.size() > 2 && rest.starts_with('"') && rest.ends_with('"')) {
				rest = rest.substr(1, rest.size() - 2);
			}
			if (!FileName(rest)) {
				return "error: compare takes the name of a .json file beside the log, with no folder";
			}
			file = rest;
			const auto text = a_core.GetHost().ReadRows(file, Parser::MAX_SIZE);
			if (!text) {
				return std::format("error: {} can't be read beside the log", file);
			}
			std::string why;
			before = FromJson(*text, why);
			if (!before) {
				return std::format("error: {}: {}", file, why);
			}
		}

		auto data = Gather(a_core, std::format("{:%Y-%m-%d %H:%M} UTC", std::chrono::floor<std::chrono::minutes>(std::chrono::system_clock::now())));
		if (data.Frames() == 0 && data.rows == 0) {
			return "error: nothing has been recorded yet (enginetrace on)";  // and an earlier report stays as it is
		}
		if (a_fill) {
			a_fill(a_core, data);
		}
		if (before) {
			data.comparison = Compare(data, *before, file);
		}
		const auto json = std::format("{}-report.json", RECEIVER), html = std::format("{}-report.html", RECEIVER);
		for (const auto& [name, text] : { std::pair{ json, ToJson(data) }, std::pair{ html, ToHtml(data) } }) {
			if (!a_core.GetHost().WriteRows(name, Lines(text))) {
				return std::format("error: {} could not be written", name);
			}
		}
		return std::format("report: probes={} frames={} rows={} dropped={} lost={}{} -> {}, {}", data.probes.size(), data.Frames(), data.rows, data.dropped, data.lost,
			before ? std::format(" compared={}", file) : std::string{}, html, json);
	}
}
