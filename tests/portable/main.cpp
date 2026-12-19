#ifdef _WIN32
#include <process.h>
#endif
#include "hailstone_resume_test.h"
#include "hailstone_resync_test.h"

int main()
{
	Test::TextOutput output(Test::TextOutput::Verbose);
	Test::Suite tests;
	tests.add(new HailstoneResumeTest());
	tests.add(new HailstoneResyncTest());
	return tests.run(output) ? 0 : 1;
}
