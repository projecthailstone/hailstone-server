// How the row form presents a large table: named sections, plain labels and value widgets. A column a layout does not
// name is still shown (under "Other columns"), and a table without a layout keeps the generic groups.
export type Widget =
	/** A fixed list of stored values and their names. A stored value outside the list stays selectable. */
	| { kind: 'select'; options: Record<string, string> }
	/** A bit mask edited as checkboxes. Bits the list does not name are kept as they are. */
	| { kind: 'flags'; bits: { label: string; value: number }[] }
	/** A 0/1 column. */
	| { kind: 'toggle' };

export interface Field {
	label?: string;
	hint?: string;
	widget?: Widget;
}

export interface Section {
	title: string;
	columns: string[];
	/** Closed until opened, unless a column in it was changed or has a problem. */
	collapsed?: boolean;
}

export interface Layout {
	sections: Section[];
	fields: Record<string, Field>;
}
