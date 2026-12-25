/* Hailstone Server — Copyright (C) 2026 Project Hailstone
 * This program is free software: you can redistribute it and/or modify it under
 * the terms of the GNU General Public License as published by the Free Software
 * Foundation, either version 3 of the License, or (at your option) any later version.
 */
#include "zone/raycast_mesh.h"

#include <cmath>
#include <iostream>
#include <stdexcept>
#include <vector>

int main() try
{
	const float source[] = {0.0f, 0.0f, 0.0f, 10.0f, 0.0f, 0.0f, 0.0f, 10.0f, 0.0f};
	const RmUint32 indices[] = {0, 1, 2};
	RaycastMesh* mesh = createRaycastMesh(3, source, 1, indices);
	if (!mesh) throw std::runtime_error("collision mesh creation failed");
	std::vector<float> chunk;
	if (mesh->triangleCount() != 1 || !mesh->copyTriangleChunk(0, 1, chunk) || chunk.size() != 9)
		throw std::runtime_error("one triangle did not export as nine coordinates");
	for (size_t i = 0; i < chunk.size(); ++i)
		if (!std::isfinite(chunk[i]) || chunk[i] != source[i]) throw std::runtime_error("exported triangle changed vertex order or coordinates");
	if (mesh->copyTriangleChunk(1, 1, chunk) || !chunk.empty()) throw std::runtime_error("out-of-range triangle chunk was accepted");
	const float from[] = {2.0f, 2.0f, 10.0f}, to[] = {2.0f, 2.0f, -10.0f};
	float hit[3] = {}, distance = 0.0f;
	if (!mesh->raycast(from, to, hit, nullptr, &distance) || std::abs(hit[0] - 2.0f) > 0.001f ||
	    std::abs(hit[1] - 2.0f) > 0.001f || std::abs(hit[2]) > 0.001f || std::abs(distance - 10.0f) > 0.001f)
		throw std::runtime_error("collision ray did not return the nearest terrain intersection");
	const float miss_from[] = {20.0f, 20.0f, 10.0f}, miss_to[] = {20.0f, 20.0f, -10.0f};
	if (mesh->raycast(miss_from, miss_to, hit, nullptr, &distance)) throw std::runtime_error("collision ray hit outside the terrain triangle");
	mesh->release();
	std::cout << "PASS raycast mesh bounded collision export\n";
	return 0;
} catch (const std::exception& error) {
	std::cerr << "FAIL raycast mesh bounded collision export: " << error.what() << '\n';
	return 1;
}
