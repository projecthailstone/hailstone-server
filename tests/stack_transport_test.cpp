#include "common/hs_stack_key.h"
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <sys/stat.h>
#include <unistd.h>

static void Check(bool ok, const char* msg) {
    if (!ok) {
        std::fprintf(stderr, "FAIL: %s\n", msg);
        std::abort();
    }
}

void TestStackTransport() {
    using namespace hs::crash;
    char tmpl[] = "/tmp/hs_stack_XXXXXX";
    Check(::mkdtemp(tmpl) != nullptr, "mkdtemp");
    const std::string dir = tmpl, key(64, 'a'), other(64, 'b');
    struct stat st;
    auto exists = [&](const std::string& p) { return ::lstat(p.c_str(), &st) == 0; };
    auto put = [](const std::string& p, const std::string& s) {
        std::ofstream f(p, std::ios::binary);
        f << s;
        f.close();
        Check(!f.fail(), "setup write");
    };

    const auto p = NewStackPath(dir), q = NewStackPath(dir);
    Check(!p.empty() && !q.empty() && p != q, "unique paths");
    Check(p.starts_with(dir + "/stack-") && p.size() == dir.size() + 43, "path format");
    const auto id = StackIdFromPath(p);
    Check(id.size() == 32 && id.find_first_not_of("0123456789abcdef") == std::string::npos,
          "launch ID extracted from validated path");
    Check(StackPathMatchesState(dir, p, id), "launch identity bound to state directory");
    auto mismatched_id = id;
    mismatched_id[0] = mismatched_id[0] == 'a' ? 'b' : 'a';
    Check(!StackPathMatchesState(dir, p, mismatched_id), "mismatched persisted launch ID rejected");
    Check(!StackPathMatchesState(dir + "/other", p, id), "persisted stack path outside state directory rejected");
    Check(!StackPathMatchesState(dir, "", ""), "missing persisted launch identity rejected");
    Check(StackIdFromPath("relative/stack-" + id + ".key").empty(), "relative launch path rejected");
    Check(StackIdFromPath(dir + "/stack-" + std::string(32, 'A') + ".key").empty(), "noncanonical launch ID rejected");
    Check(!exists(p), "no creation");
    Check(NewStackPath("").empty() && NewStackPath("rel").empty(), "bad state dir");

    const mode_t old = ::umask(0277);
    WriteStackKey(p, key);
    ::umask(old);
    Check(exists(p) && (st.st_mode & 0777) == 0600, "mode 0600");
    WriteStackKey(p, other);
    Check(TakeStackKey(p) == key, "round trip, no overwrite");
    Check(!exists(p) && TakeStackKey(p).empty(), "one shot");

    for (const auto& bad : {std::string(), std::string(63, 'a'),
                            std::string(65, 'a'), std::string(64, 'A')}) {
        put(q, bad);
        Check(TakeStackKey(q).empty() && !exists(q), "invalid consumed");
        WriteStackKey(q, bad);
        Check(!exists(q), "invalid key not written");
    }

    WriteStackKey("", key);
    Check(TakeStackKey("").empty(), "empty path");

    put(p, key);
    const auto rel = std::filesystem::relative(p).string();
    Check(TakeStackKey(rel).empty() && exists(p), "relative rejected");

    const auto victim = dir + "/victim";
    put(victim, key);
    auto nul = victim;
    nul += '\0';
    nul += "/stack-" + std::string(32, '0') + ".key";
    Check(TakeStackKey(nul).empty() && exists(victim), "NUL rejected");

    const auto link = NewStackPath(dir);
    Check(::symlink(p.c_str(), link.c_str()) == 0, "symlink");
    Check(TakeStackKey(link).empty() && exists(link) && exists(p), "no follow on read");
    Check(::unlink(p.c_str()) == 0, "unlink");
    WriteStackKey(link, key);
    Check(!exists(p), "no follow on write");

    const auto fifo = NewStackPath(dir);
    Check(::mkfifo(fifo.c_str(), 0600) == 0, "mkfifo");
    ::alarm(5);  // a blocking open kills the test
    WriteStackKey(fifo, key);
    Check(TakeStackKey(fifo).empty() && exists(fifo), "FIFO rejected");
    ::alarm(0);

    const auto sub = NewStackPath(dir);
    Check(::mkdir(sub.c_str(), 0700) == 0, "mkdir");
    Check(TakeStackKey(sub).empty() && exists(sub), "directory rejected");

    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
}

int main() { TestStackTransport(); }
