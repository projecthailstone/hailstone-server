#pragma once

#include "common/server_reload_types.h"

namespace hs::control {
// Both ends must understand the requested type. AA data travels through
// the content feed. The legacy Perl slot is retained only for wire numbering.
inline bool OfferedReload(int id)
{
	return id > ServerReload::ReloadTypeNone && id < ServerReload::Max &&
		id != ServerReload::PerlExportSettings && !ServerReload::IsLiveContent(id);
}
} // namespace hs::control
