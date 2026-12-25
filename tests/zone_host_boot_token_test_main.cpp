#include "tests/hs_host_protocol_test.h"
#include "tests/zone_host_list_test.h"

int main()
{
	Test::TextOutput output(Test::TextOutput::Verbose);
	HsHostProtocolTest protocol;
	ZoneHostListTest boots;
	return protocol.run(output, true) && boots.run(output, true) ? 0 : 1;
}
