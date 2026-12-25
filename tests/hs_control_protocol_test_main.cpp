#include "tests/hs_control_protocol_test.h"

int main()
{
	Test::TextOutput output(Test::TextOutput::Verbose);
	HsControlProtocolTest suite;
	return suite.run(output, true) ? 0 : 1;
}
