#pragma once

#include "common/eqemu_logsys.h"

namespace hs::zonehost {

// This host override only controls console output. Preserve destinations
// configured independently by LoadLogDatabaseSettings.
inline void SetConsoleLevel(EQEmuLogSys::LogSettings& settings, uint8 level)
{
	settings.log_to_console = level;
	settings.is_category_enabled = level > 0 || settings.log_to_file > 0 || settings.log_to_gmsay > 0 ||
		(settings.log_to_discord > 0 && settings.discord_webhook_id > 0);
}

} // namespace hs::zonehost
