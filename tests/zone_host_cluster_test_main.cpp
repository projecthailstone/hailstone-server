#include "tests/zone_host_cluster_test.h"

int main()
{
	Test::TextOutput output(Test::TextOutput::Verbose);
	ZoneHostClusterTest suite;
	return suite.run(output, true) ? 0 : 1;
}
