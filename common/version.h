/*	EQEmu: EQEmulator

	Copyright (C) 2001-2026 EQEmu Development Team

	This program is free software; you can redistribute it and/or modify
	it under the terms of the GNU General Public License as published by
	the Free Software Foundation; either version 3 of the License, or
	(at your option) any later version.

	This program is distributed in the hope that it will be useful,
	but WITHOUT ANY WARRANTY; without even the implied warranty of
	MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
	GNU General Public License for more details.

	You should have received a copy of the GNU General Public License
	along with this program. If not, see <http://www.gnu.org/licenses/>.
*/
#pragma once

#define EQEMU_PROTOCOL_VERSION "0.3.10"

// Build variables
// these get injected during the build pipeline
#define CURRENT_VERSION "23.10.3-dev" // always append -dev to the current version for custom-builds
#define LOGIN_VERSION "0.8.0"
#define COMPILE_DATE    __DATE__
#define COMPILE_TIME    __TIME__
#ifndef WIN32
#define LAST_MODIFIED    __TIME__
#else
#define LAST_MODIFIED	__TIMESTAMP__
#endif

/**
 * Every time a Database SQL is added to Github increment CURRENT_BINARY_DATABASE_VERSION
 * number and make sure you update the manifest
 *
 * Manifest: https://github.com/EQEmu/Server/blob/master/utils/sql/db_update_manifest.txt
 */

// hailstorm: the server and bots versions follow upstream EQEmu (develop) exactly. Fork-only migrations go on
// the custom track (database_update_manifest_custom.h, CUSTOM_BINARY_DATABASE_VERSION), never here.
#define CURRENT_BINARY_DATABASE_VERSION 9330
#define CURRENT_BINARY_BOTS_DATABASE_VERSION 9057
#define CUSTOM_BINARY_DATABASE_VERSION 39
// hailstorm (docs/server/hot-patch-ops.md 5.2, slice D5-3a): every custom expand entry up to this version must be
// applied before any process of this build starts (DatabaseUpdate::BootCheck); data and contract entries never are.
// It follows CUSTOM_BINARY_DATABASE_VERSION, so every expand entry this build carries is required. Set it to a number
// below only when the code is known not to need the newer expand entries yet.
#define CUSTOM_REQUIRED_EXPAND CUSTOM_BINARY_DATABASE_VERSION
