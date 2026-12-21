#pragma once

// The game's exe from disk, laid out as Windows maps it (each section at its RVA), for the tests that check the decoder's
// plans against the real game. Only when BM_GAME_EXE names the exe (Fallout4.exe or SkyrimSE.exe, as the build is for, in the version the table was read in): nothing of the
// game is in the repository, and CI has no game, so those tests say they skipped and pass.

#include "trace/Decode.h"

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace GameExe
{
	struct Loaded
	{
		std::vector<std::uint8_t>            image;
		std::vector<Trace::Decode::Function> functions;
		std::vector<Trace::Decode::Part>     parts;
		std::uint32_t                        textBegin = 0, textEnd = 0;

		[[nodiscard]] Trace::Decode::Image View() const { return { image.data(), image.size(), functions, parts, true }; }
	};

	// An environment variable's value, or nothing when it is unset or empty.
	inline std::optional<std::string> Env(const char* a_name)
	{
#ifdef _MSC_VER
		char*       value = nullptr;
		std::size_t size = 0;
		if (_dupenv_s(&value, &size, a_name) != 0 || !value) {
			return std::nullopt;
		}
		std::unique_ptr<char, decltype(&std::free)> owned{ value, &std::free };
		std::string                                 text{ value };
#else
		const char* value = std::getenv(a_name);
		if (!value) {
			return std::nullopt;
		}
		std::string text{ value };
#endif
		if (text.empty()) {
			return std::nullopt;
		}
		return text;
	}

	inline std::optional<std::filesystem::path> Path()
	{
		if (const auto text = Env("BM_GAME_EXE")) {
			return std::filesystem::path{ *text };
		}
		return std::nullopt;
	}

	template <class T>
	T At(const std::vector<std::uint8_t>& a_file, std::size_t a_offset)
	{
		T value{};
		if (a_offset + sizeof(T) <= a_file.size()) {
			std::memcpy(&value, a_file.data() + a_offset, sizeof(T));
		}
		return value;
	}

	// The exe at BM_GAME_EXE, mapped; nothing when the variable is unset or the file isn't a PE32+ image.
	inline std::optional<Loaded> Load()
	{
		const auto path = Path();
		if (!path) {
			return std::nullopt;
		}
		std::ifstream file{ *path, std::ios::binary };
		if (!file) {
			return std::nullopt;
		}
		const std::vector<std::uint8_t> raw{ std::istreambuf_iterator<char>{ file }, std::istreambuf_iterator<char>{} };
		const auto                      pe = At<std::uint32_t>(raw, 0x3C);
		if (At<std::uint32_t>(raw, pe) != 0x00004550 || At<std::uint16_t>(raw, pe + 24) != 0x20B) {
			return std::nullopt;
		}
		const auto sections = At<std::uint16_t>(raw, pe + 6);
		const auto optional = At<std::uint16_t>(raw, pe + 20);
		const auto sizeOfImage = At<std::uint32_t>(raw, pe + 24 + 56);
		const auto pdataRva = At<std::uint32_t>(raw, pe + 24 + 112 + 3 * 8);
		const auto pdataSize = At<std::uint32_t>(raw, pe + 24 + 112 + 3 * 8 + 4);
		Loaded     out;
		out.image.assign(sizeOfImage, 0);
		for (std::uint16_t s = 0; s < sections; ++s) {
			const auto header = pe + 24 + optional + 40u * s;
			const auto virtualSize = At<std::uint32_t>(raw, header + 8);
			const auto rva = At<std::uint32_t>(raw, header + 12);
			const auto rawSize = At<std::uint32_t>(raw, header + 16);
			const auto rawAt = At<std::uint32_t>(raw, header + 20);
			const auto size = std::min({ virtualSize, rawSize, static_cast<std::uint32_t>(raw.size() - std::min<std::size_t>(rawAt, raw.size())) });
			if (rva + static_cast<std::size_t>(size) <= out.image.size()) {
				std::memcpy(out.image.data() + rva, raw.data() + rawAt, size);
			}
			if (std::memcmp(raw.data() + header, ".text", 6) == 0) {
				out.textBegin = rva;
				out.textEnd = rva + virtualSize;
			}
		}
		out.functions.resize(pdataSize / sizeof(Trace::Decode::Function));
		std::memcpy(out.functions.data(), out.image.data() + pdataRva, out.functions.size() * sizeof(Trace::Decode::Function));
		out.parts = Trace::Decode::ChainedParts({ out.image.data(), out.image.size(), out.functions });
		return out;
	}
}
