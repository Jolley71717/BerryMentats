#pragma once

#include <cstdint>
#include <string>

// The console command (Console.cpp): `enginetrace <args>` hands <args> to Trace::Command and prints its reply.
namespace Plugin::Console
{
	// At plugin load: takes over an unused console command for ours. What was done, or why not, for the log.
	std::string Install(std::uint32_t a_mainThread);

	// On the main thread, from the frame call: runs the lines that came on another thread since the last frame.
	void RunQueued();
}
