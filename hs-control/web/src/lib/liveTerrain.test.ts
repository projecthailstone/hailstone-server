import { describe, expect, it } from 'vitest';
import { terrainPickRay } from './liveTerrain';

describe('terrainPickRay', () => {
	it('casts a center-screen ray through the camera target using the renderer camera', () => {
		const ray = terrainPickRay(50, 50, { left: 0, top: 0, width: 100, height: 100 }, [1, 2, 3], 0, Math.PI / 2, 100, 10);
		expect(ray).not.toBeNull();
		expect(ray?.from[0]).toBeCloseTo(1);
		expect(ray?.from[1]).toBeCloseTo(2);
		expect(ray?.from[2]).toBeCloseTo(103);
		expect(ray?.to[0]).toBeCloseTo(1);
		expect(ray?.to[1]).toBeCloseTo(2);
		expect(ray?.to[2]).toBeLessThan(-9000);
	});

	it('produces a finite corner ray long enough to reach the far map boundary', () => {
		const ray = terrainPickRay(800, 20, { left: 0, top: 0, width: 800, height: 400 }, [0, 0, 0], 0.72, 0.65, 180000, 175000);
		expect(ray).not.toBeNull();
		const direction = ray!.to.map((value, index) => value - ray!.from[index]);
		expect(direction.every(Number.isFinite)).toBe(true);
		expect(Math.hypot(...direction)).toBeGreaterThan(300000);
		const eye = [Math.cos(0.65) * Math.cos(0.72), Math.cos(0.65) * Math.sin(0.72), Math.sin(0.65)];
		const viewDepth = 180000 - ray!.to.reduce((sum, value, index) => sum + value * eye[index], 0);
		expect(viewDepth).toBeCloseTo(355002, 3);
	});

	it('rejects invalid canvas dimensions and camera values', () => {
		expect(terrainPickRay(50, 50, { left: 0, top: 0, width: 0, height: 100 }, [0, 0, 0], 0, 0.5, 100, 10)).toBeNull();
		expect(terrainPickRay(50, 50, { left: 0, top: 0, width: 100, height: 100 }, [0, Infinity, 0], 0, 0.5, 100, 10)).toBeNull();
		expect(terrainPickRay(50, 50, { left: 0, top: 0, width: 100, height: 100 }, [2000000, 0, 0], 0, 0.5, 100, 10)).toBeNull();
	});
});
