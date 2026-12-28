#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <string>
#include <string_view>

// The DLLs loaded in the game and what address is whose: "+1A2B" for the game's exe, "SomeMod.dll+1A2B" for another
// module. Game-free (Trace.cpp fills it), fixed in size, and read without a lock or an allocation, so the crash writer
// (CrashTail.h) can use it on whatever thread faulted. A name is the file's alone, never its folder.
namespace Trace
{
	struct Module
	{
		std::uintptr_t       base = 0;
		std::size_t          size = 0;
		std::array<char, 64> name{};  // cut to fit, always ended by a 0
		bool                 game = false;

		[[nodiscard]] std::string_view Name() const noexcept { return { name.data() }; }
	};

	class ModuleMap
	{
	public:
		static constexpr std::size_t MAX = 512;

		// False when it is full. Filled before it is shared: Add is no reader's concern (Trace.cpp swaps whole maps).
		bool Add(std::uintptr_t a_base, std::size_t a_size, std::string_view a_name, bool a_game)
		{
			if (count == MAX) {
				return false;
			}
			auto& m = modules[count];
			m = { .base = a_base, .size = a_size, .game = a_game };
			std::copy_n(a_name.data(), (std::min)(a_name.size(), m.name.size() - 1), m.name.data());
			++count;
			return true;
		}

		void Clear() { count = 0; }

		[[nodiscard]] const Module* Find(std::uint64_t a_address) const noexcept
		{
			for (std::size_t i = 0; i < count; ++i) {
				if (a_address >= modules[i].base && a_address - modules[i].base < modules[i].size) {
					return &modules[i];
				}
			}
			return nullptr;
		}

		[[nodiscard]] std::size_t Count() const noexcept { return count; }

		// "+RVA" in the game, "Name.dll+RVA" in another module, "?ADDRESS" in none (a trampoline, a DLL loaded since), and
		// nothing for 0.
		[[nodiscard]] std::string Describe(std::uint64_t a_address) const
		{
			if (a_address == 0) {
				return {};
			}
			const auto m = Find(a_address);
			if (!m) {
				return std::format("?{:X}", a_address);
			}
			return std::format("{}+{:X}", m->game ? std::string_view{} : m->Name(), a_address - m->base);
		}

	private:
		std::array<Module, MAX> modules{};
		std::size_t             count = 0;
	};
}
