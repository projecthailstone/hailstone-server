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

// Retired (docs/server/content-registry.md, section 7.4): world builds the items and spells bases of the content
// registry at its boot now, under <shared memory folder>/content. This program stays one step longer so launchers
// that still run it before world keep working: it says so and exits 0, whatever its arguments.

#include <cstdio>

int main(int argc, char **argv)
{
	(void) argc;
	(void) argv;
	std::printf(
		"shared_memory is retired: world builds items and spells (the content registry) when it starts. "
		"Nothing to do.\n"
	);
	return 0;
}
