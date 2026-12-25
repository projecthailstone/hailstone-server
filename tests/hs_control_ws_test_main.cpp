#include "tests/hs_control_ws_test.h"

int main()
{
	Test::TextOutput output(Test::TextOutput::Verbose);
	HsControlWsTest suite;
	return suite.run(output, true) ? 0 : 1;
}
