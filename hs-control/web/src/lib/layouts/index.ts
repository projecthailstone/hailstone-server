import type { Layout } from './types';
import { spellsLayout } from './spells';

export type { Field, Layout, Section, Widget } from './types';

/** Table name to layout. */
export const layouts: Record<string, Layout> = {
	spells_new: spellsLayout,
};
