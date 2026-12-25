#include <string>
#include "common/hs_stack_key.h"
#include "common/hs_release.h"
#include <cstdio>
#include <cstdlib>
static void Check(bool ok, const char* msg) {
    if (!ok) {
        std::fprintf(stderr, "FAIL: %s\n", msg);
        std::abort();
    }
}

void TestStackKey() {
  using std::string;
  auto K = [](const string& s) { return hs::crash::StackKey(s); };
  auto H = [](const string& s) { return hs::release::Sha256Hex(s); };
  const string G = "#0  f () at /p/f.cpp:1\r\n", one = H("f.cpp:1\n");
  auto rep = [](const string& s, int n) { string r; while (n--) r += s; return r; };

  Check(K(G) == one, "exact digest");
  Check(K("#7 0x00007f00 in f (p=0x1) at /home/u/f.cpp:1:5\r\n") == one, "64-bit, column");
  Check(K("#0 0x0804 in f (p=2) at /other/f.cpp:1\r\n") == one, "32-bit, path");
  Check(K("C:\\a b\\f.cpp (1): app!run\r\n") == one, "windows");
  Check(K("Thread 1 (LWP 2):\r\nwarning: x\r\n" + G) == one, "diagnostics");

  const string A = "#0 a () at /p/a.cc:2\r\n", B = "#1 b () at /p/b.h:3\r\n";
  Check(K(A + B) == H("a.cc:2\nb.h:3\n"), "order");
  Check(K(B + A) == H("b.h:3\na.cc:2\n"), "reversed");
  Check(K(G + G) == H("f.cpp:1\nf.cpp:1\n"), "duplicates");

  for (const char* e : {"cpp", "cc", "c", "h", "hpp", "hxx", "cxx", "hh", "inl"})
    Check(K("#0 f () at /p/A_1.+-." + string(e) + ":999999999\r\n") ==
              H("A_1.+-." + string(e) + ":999999999\n"), "suffix, max line");

  auto at = [](const string& tail) { return "#0 f () at /p/" + tail + "\r\n"; };
  for (const string& bad : {at("f.py:1"), at("f.cpp:0"), at("f.cpp:1000000000"),
                            at("f.cpp:-1"), at("f.cpp"), at("f.cpp:1 junk"),
                            at("a%b.cpp:1"), at("\xC3\xA9.cpp:1"),
                            at(string(117, 'a') + ".cpp:1"), string("at /p/f.cpp:1\r\n")}) {
    Check(K(bad).empty(), "bad frame alone");
    Check(K(bad + G) == one, "bad frame ignored");
  }
  const string name = string(116, 'a') + ".cpp";
  Check(K(at(name + ":1")) == H(name + ":1\n"), "name 120");
  const string z = K(at("f.cpp:007"));
  Check(z.empty() || z == H("f.cpp:7\n"), "leading zeros");

  Check(K("").empty() && K("noise\r\n").empty(), "no frames");
  Check(K("\xFF\xFE\r\n").empty(), "binary junk");
  Check(K(G + string(1, '\0') + "\r\n").empty(), "NUL");

  Check(K(G + rep("x\r\n", 9999)) == one, "10000 lines");
  Check(K(G + rep("x\r\n", 10000)).empty(), "10001 lines");
  Check(K(G + string(8190, 'x') + "\r\n") == one, "long line ok");
  Check(K(G + string(8193, 'x') + "\r\n").empty(), "line too long");

  string big = G;
  while (big.size() + 1002 <= 1048576) big += string(1000, 'x') + "\r\n";
  big += string(1048576 - big.size(), 'x');
  Check(K(big) == one, "exactly 1MiB");
  Check(K(big + "x").empty(), "over 1MiB");

  Check(K(rep(G, 256)) == H(rep("f.cpp:1\n", 256)), "256 frames");
  Check(K(rep(G, 257)).empty(), "257 frames");
	const auto expected = hs::release::Sha256Hex("worker.cpp:42\n");
	const auto matches = [&](std::string_view in) {
	    return hs::crash::StackKey(in) == expected;
	};
	const auto rejects = [](std::string_view in) {
	    return hs::crash::StackKey(in).empty();
	};
	Check(matches("#0 f () at /src/worker.cpp:42\n"), "gdb absolute");
	Check(matches("#1 f () at ../zone/worker.cpp:42\n"), "gdb relative");
	Check(matches("#2 f () at worker.cpp:42\n"), "gdb bare");
	Check(matches("#3 f () at worker.cpp:42:7\n"), "gdb column");
	Check(matches("C:\\src\\worker.cpp (42): DoWork\n"), "windows drive");
	Check(rejects("#0  at worker.cpp:42\n"), "gdb blank symbol");
	Check(rejects("C:\\src\\worker.cpp (42): \n"), "windows blank symbol");
	Check(rejects("C:\\src\\worker.cpp (42): (function-name not available)\n"), "windows no symbol");
	Check(rejects("Warning (5): failed\n"), "windows diagnostic");
}

int main(int argc, char* argv[]) {
    if (argc == 2 && std::string_view(argv[1]) == "--fixture-stdin") {
        const char* stack_path = std::getenv("HS_NODE_STACK_PATH");
        if (!stack_path || !*stack_path) return 2;

        // Keeps at most the first 1 MiB; embedded NULs are preserved.
        std::string report(1u << 20, '\0');
        report.resize(std::fread(report.data(), 1, report.size(), stdin));
        if (std::ferror(stdin)) return 2;

        hs::crash::SaveStackKey(report);

        // Do not use TakeStackKey: it would delete the file the parent needs.
        const std::string key = hs::crash::StackKey(report);
        if (!key.empty()) std::printf("%s\n", key.c_str());
        return 0;
    }
    if (argc == 3 && std::string_view(argv[1]) == "--fixture-exit") {
        if (!std::getenv("HS_NODE_STACK_PATH")) return 2;

        const std::string_view variant = argv[2];
        std::string_view report;
        if (variant == "gdb" || variant == "clean")
            report = "#0  0x0000000000000001 in Crash () at /src/worker.cpp:42\n";
        else if (variant == "win")
            report = "C:\\src\\worker.cpp (42): Crash\n";
        else if (variant == "changed")
            report = "#0  0x0000000000000001 in Crash () at /src/worker.cpp:43\n";
        else if (variant == "missing")
            report = "synthetic failure without frames\n";
        else
            return 2;

        hs::crash::SaveStackKey(report);
        return variant == "clean" ? 0 : 1;
    }
    TestStackKey();
}
