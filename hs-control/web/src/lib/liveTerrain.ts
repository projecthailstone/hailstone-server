export interface TerrainRect {
	left: number;
	top: number;
	width: number;
	height: number;
}

export interface TerrainRay {
	from: number[];
	to: number[];
}

export function terrainPickRay(
	clientX: number,
	clientY: number,
	rect: TerrainRect,
	center: number[],
	yaw: number,
	pitch: number,
	distance: number,
	radius: number,
): TerrainRay | null {
	if (center.length !== 3 || !center.every(Number.isFinite) || ![clientX, clientY, rect.left, rect.top,
		rect.width, rect.height, yaw, pitch, distance, radius].every(Number.isFinite) ||
		rect.width <= 0 || rect.height <= 0 || distance <= 0 || radius < 0) return null;
	const ndcX = ((clientX - rect.left) / rect.width) * 2 - 1;
	const ndcY = 1 - ((clientY - rect.top) / rect.height) * 2;
	const aspect = rect.width / rect.height, scale = 1.25;
	const cp = Math.cos(pitch), sp = Math.sin(pitch), cy = Math.cos(yaw), sy = Math.sin(yaw);
	const eye = [cp * cy, cp * sy, sp];
	const right = [-sy, cy, 0], up = [-sp * cy, -sp * sy, cp];
	const dir = [
		-eye[0] + right[0] * ndcX * aspect / scale + up[0] * ndcY / scale,
		-eye[1] + right[1] * ndcX * aspect / scale + up[1] * ndcY / scale,
		-eye[2] + right[2] * ndcX * aspect / scale + up[2] * ndcY / scale,
	];
	const magnitude = Math.hypot(...dir);
	const forward = -(dir[0] * eye[0] + dir[1] * eye[1] + dir[2] * eye[2]);
	if (!Number.isFinite(forward) || forward <= 0 || !Number.isFinite(magnitude) || magnitude <= 0) return null;
	const targetDepth = Math.max(10000, distance + radius + 2);
	const length = targetDepth * magnitude / forward;
	const from = center.map((value, index) => value + eye[index] * distance);
	const to = from.map((value, index) => value + dir[index] / magnitude * length);
	return [...from, ...to].every(value => Number.isFinite(value) && Math.abs(value) <= 2000000) ? { from, to } : null;
}
