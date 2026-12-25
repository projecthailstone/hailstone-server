#include "tests/hs_control_routes_test.h"

int main()
{
	Test::TextOutput output(Test::TextOutput::Verbose);
	HsControlRoutesTest suite;
	return suite.run(output, true) ? 0 : 1;
}
