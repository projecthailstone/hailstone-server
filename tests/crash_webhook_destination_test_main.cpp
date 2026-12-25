#include "tests/crash_webhook_destination_test.h"

int main()
{
	Test::TextOutput output(Test::TextOutput::Verbose);
	hs::control::CrashWebhookDestinationTest suite;
	return suite.run(output, true) ? 0 : 1;
}
