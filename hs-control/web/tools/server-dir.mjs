import { resolve } from 'node:path';
import { fileURLToPath } from 'node:url';

// The server's source folder, for tests that compare the GUI's tables with the C++ headers. build.cmake runs the
// tests from a copy of this folder and names the original.
export default process.env.HS_SERVER_DIR
	? resolve(process.env.HS_SERVER_DIR)
	: fileURLToPath(new URL('../../..', import.meta.url));
