#pragma once

#include <cstdint>
#include <string>

// The console command (Console.cpp): `enginetrace <args>` hands <args> to Trace::Command and prints its reply.
namespace Plugin::Console
{
	// At plugin load, after the frame call: takes over an unused console command for ours. A line run on another thread
	// waits for the next frame when a_frameCall (the frame call went in), and is refused otherwise. What was done, or why
	// not, for the log.
	std::string Install(std::uint32_t a_mainThread, bool a_frameCall);

	// On the main thread, from the frame call: runs the lines that came on another thread since the last frame.
	void RunQueued();
}
