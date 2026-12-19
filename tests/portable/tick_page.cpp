#include "common/hs_tick_page.h"

#include <chrono>
#include <filesystem>
#include <iostream>
#include <thread>

int main()
{
	namespace tick = hs::tickpage;
	const auto dir = std::filesystem::current_path();
	const auto path = (dir / "protocol-worker.page").string();
	tick::Writer writer;
	std::string error;
	if (!writer.Open(path, "worker", 2, &error)) {
		std::cerr << error << std::endl;
		return 1;
	}
	const int slot = writer.Claim(1, 0, "town");
	if (slot < 0) return 2;
	const auto start = tick::MonotonicMs();
	writer.Begin(slot, start);
	const auto page = tick::ReadFile(path, &error);
	if (!page || page->slots.size() != 1 || !page->slots.front().InTick() || !page->pid) return 3;
	std::this_thread::sleep_for(std::chrono::milliseconds(50));
	const auto finish = tick::MonotonicMs();
	if (!start || finish <= start) return 4;
	writer.End(slot, finish);
	const auto done = tick::ReadFile(path, &error);
	if (!done || done->slots.size() != 1 || done->slots.front().InTick()) return 5;
	writer.Close(true);
	return std::filesystem::exists(path) ? 6 : 0;
}
