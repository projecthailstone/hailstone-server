#include "hs-node/windows_child.h"

#include <cstdlib>
#include <iostream>

int main(int argc, char** argv)
{
	using namespace hs::node::win;
	if (argc > 1) {
		if (argc != 5 || std::string(argv[2]) != "two words" || std::string(argv[3]) != "quote\"tail\\" || *argv[4]) return 3;
		auto inherited = [](const char* key) {
			const auto value = std::getenv(key);
			return value ? reinterpret_cast<HANDLE>(std::strtoull(value, nullptr, 10)) : nullptr;
		};
		if (!SetEvent(inherited("HS_NODE_PULSE_HANDLE"))) return 4;
		return WaitForSingleObject(inherited("HS_NODE_STOP_HANDLE"), 10000) == WAIT_OBJECT_0 ? 7 : 5;
	}
	const auto dir = std::filesystem::current_path();
	const auto exe = std::filesystem::absolute(argv[0]).string();
	for (bool force : {false, true}) {
		Child worker;
		std::string error;
		if (!worker.Start({exe, "child", "two words", "quote\"tail\\", ""}, {}, dir, dir / "child.log", true, error)) {
			std::cerr << error << std::endl;
			return 1;
		}
		int status = 0;
		const auto end = GetTickCount64() + 15000;
		while (!worker.Pulse()) {
			if (worker.Exited(status) || GetTickCount64() >= end) return 2;
			Sleep(10);
		}
		if (force) worker.Kill();
		else worker.Stop();
		while (!worker.Exited(status)) {
			if (GetTickCount64() >= end) return 6;
			Sleep(10);
		}
		if (status != (force ? 137 : 7)) return 9;
	}
	return 0;
}
