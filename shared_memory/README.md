`shared_memory` is retired.

World builds the items and spells (and the AA rows) of the content registry when it starts, under
`<shared memory folder>/content/`, and zones map what it wrote (docs/server/content-registry.md, section 7.4).
This program is kept one step longer so launchers and scripts that still run it before world keep working: it prints
a notice and exits 0, whatever its arguments. Remove it from start scripts.
