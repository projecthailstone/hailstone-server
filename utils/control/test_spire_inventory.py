import contextlib
import hashlib
import io
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

import spire_inventory as inventory


class InventoryTest(unittest.TestCase):
    @staticmethod
    def inventory_report(rows):
        return "## Workflow inventory\n| Views | Finding | Evidence |\n| --- | --- | --- |\n" + rows + "\n"

    def setUp(self):
        work = tempfile.TemporaryDirectory()
        self.addCleanup(work.cleanup)
        self.root = Path(work.name)
        for folder in ("frontend/src", "internal/models", "docs/server", "common"):
            (self.root / folder).mkdir(parents=True)
        self.router = self.root / "frontend/src/router.ts"
        self.router.write_bytes(("component: () => import('./Editor.vue')\n" * 2).encode("utf-8"))
        (self.root / "internal/models/editor.go").write_text(
            'func Connection() string { return "eqemu_content" }\nfunc TableName() string { return "items" }', encoding="utf-8"
        )
        (self.root / "common/content_tables.cpp").write_text('Content("items", "items")', encoding="utf-8")
        self.report = self.root / "docs/server/spire-parity.md"
        self.digest = hashlib.sha256(self.router.read_bytes()).hexdigest()

    def scan(self, rows, strict=True):
        report = self.inventory_report(rows) + "\n## Reproduce the inventory\n" + f"Router SHA-256 `{self.digest}`\n"
        self.report.write_text(report, encoding="utf-8")
        argv = ["spire_inventory.py", str(self.root)] + (["--require-verified"] if strict else [])
        with patch.object(inventory, "ROOT", self.root), patch("sys.argv", argv), \
                contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(io.StringIO()):
            return inventory.main()

    def test_classification_does_not_imply_parity(self):
        for finding in ("Partial", "Gap", "Review"):
            row = f"| `Editor` | {finding} | Pending. |"
            self.assertEqual(self.scan(row, strict=False), 0)
            self.assertEqual(self.scan(row), 1)

    def test_only_explicit_whole_component_exclusions_count(self):
        with self.assertRaises(ValueError):
            inventory.classifications(self.inventory_report("| `Release` | Excluded | Still handles crashes. |"))
        self.router.write_bytes(b"component: () => import('./Coffee.vue')\n")
        self.digest = hashlib.sha256(self.router.read_bytes()).hexdigest()
        self.assertEqual(self.scan("| `Coffee` | Excluded | Presentation demo. |"), 0)
        self.assertEqual(self.scan("| `Coffee` | Review | Unclear. |"), 1)

    def test_route_change_invalidates_verified_entry(self):
        row = "| `Editor` | Verified | [Evidence](example.md) |"
        self.assertEqual(self.scan(row), 0)
        self.router.write_bytes(("// changed routing\n" + self.router.read_text(encoding="utf-8")).encode("utf-8"))
        self.assertEqual(self.scan(row), 1)

    def test_route_parser_rejects_comment_offsetting_static_component(self):
        router = "// { component: () => import('./Old.vue') }, /* ignored\n*/\n{ component: StaticView },\n"
        with self.assertRaisesRegex(ValueError, "router component format|Slash expression"):
            inventory.route_components(router)

    def test_route_parser_rejects_same_named_views_from_different_paths(self):
        router = "component: () => import('./admin/Editor.vue'),\ncomponent: () => import('./tools/Editor.vue'),\n"
        with self.assertRaisesRegex(ValueError, "Same-named views"):
            inventory.route_components(router)

    def test_route_parser_rejects_quoted_static_key_but_ignores_text(self):
        with self.assertRaisesRegex(ValueError, "quoted router component key"):
            inventory.route_components('{ "component": StaticView }\n')
        router = "const label = '\"component\": StaticView';\ncomponent: () => import('./Editor.vue')\n"
        self.assertEqual(inventory.route_components(router), ["Editor"])

    def test_route_parser_rejects_regex_or_computed_static_components(self):
        for router in (
            "const a = { p: x.replace(/\\//g, '-'), component: StaticView }\ncomponent: () => import('./Editor.vue')\n",
            "const q = /'/\n{ component: StaticView }\nconst r = /'/\ncomponent: () => import('./Editor.vue')\n",
            '{ ["component"]: StaticView }\ncomponent: () => import(\'./Editor.vue\')\n',
        ):
            with self.subTest(router=router), self.assertRaises(ValueError):
                inventory.route_components(router)

    def test_route_parser_ignores_comment_only_duplicate(self):
        router = "// component: () => import('./Old.vue')\ncomponent: () => import('./Editor.vue') // component: () => import('./AlsoOld.vue')\n"
        self.assertEqual(inventory.route_components(router), ["Editor"])

    def test_route_parser_does_not_read_comment_markers_inside_import_path(self):
        router = "component: () => import('./views/http://mirror/Editor.vue')\n"
        self.assertEqual(inventory.route_components(router), ["Editor"])

    def test_content_model_scan_ignores_commented_out_models(self):
        model = self.root / "internal/models/editor.go"
        model.write_text(
            '// func Connection() string { return "eqemu_content" }\n'
            '// func TableName() string { return "retired" }\n'
            'func Connection() string { return "eqemu_content" }\n'
            'func TableName() string { return "items" }\n', encoding="utf-8"
        )
        self.assertEqual(inventory.content_models(self.root), {"items"})

    def test_content_model_scan_ignores_go_raw_strings_and_test_files(self):
        model = self.root / "internal/models/editor.go"
        model.write_text(
            'var doc = `\\`\n'
            '// func (Old) Connection() string { return "eqemu_content" }\n'
            '// func (Old) TableName() string { return "retired" }\n'
            'func (Item) Connection() string { return "eqemu_content" }\n'
            'func (Item) TableName() string { return "items" }\n', encoding="utf-8"
        )
        (self.root / "internal/models/editor_test.go").write_text(
            'func (Fake) Connection() string { return "eqemu_content" }\n'
            'func (Fake) TableName() string { return "fake" }\n', encoding="utf-8"
        )
        self.assertEqual(inventory.content_models(self.root), {"items"})
        with self.assertRaisesRegex(ValueError, "one literal return"):
            inventory.go_method_returns('func (Item) TableName() string { if yes { return "items" }; return "other" }', "TableName")
        self.assertEqual(
            inventory.go_method_returns('var doc = `func (Fake) TableName() string { return "fake" }`\nfunc (Item) TableName() string { return "items" }', "TableName"),
            ["items"],
        )

    def test_content_catalog_scan_ignores_comments_and_string_literals(self):
        source = '// Content("retired", "retired")\nContent("items", "items");\n'
        source += 'const char* note = "Reloads(\\\"fake\\\")";\n'
        self.assertEqual(inventory.content_catalog_tables(source), {"items"})
        with self.assertRaisesRegex(ValueError, "Unrecognized Hailstone content table descriptor"):
            inventory.content_catalog_tables('Content(table_name, "items");\n')

    def test_duplicate_rows_are_rejected_independent_of_strict_mode(self):
        rows = "| `Editor` | Verified | [Evidence](example.md) |\n| `Editor` | Gap | Pending. | "
        self.assertEqual(self.scan(rows, strict=False), 1)

    def test_malformed_component_row_is_not_silently_ignored(self):
        self.report.write_text(
            "## Workflow inventory\n| Views | Finding | Evidence |\n| --- | --- | --- |\n"
            "| `Editor` | Verified | [Evidence](example.md) | extra |\n\n"
            f"## Reproduce the inventory\nRouter SHA-256 `{self.digest}`\n", encoding="utf-8"
        )
        argv = ["spire_inventory.py", str(self.root), "--require-verified"]
        with patch.object(inventory, "ROOT", self.root), patch("sys.argv", argv), \
                contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(io.StringIO()):
            with self.assertRaisesRegex(SystemExit, "Malformed inventory row"):
                inventory.main()

    def test_inventory_table_rejects_extra_columns_and_bad_component_names(self):
        for row in (
            "| `Editor` | Verified | No evidence | [link](example.md) |",
            "| `Editor, ` | Partial | Empty component name. |",
            "| Editor | Gap | Missing code formatting. |",
        ):
            with self.subTest(row=row), self.assertRaisesRegex(ValueError, "Malformed|Invalid component"):
                inventory.classifications(self.inventory_report(row))

    def test_indented_inventory_duplicates_are_counted(self):
        rows = "| `Editor` | Verified | [Evidence](example.md) |\n  | `Editor` | Gap | Duplicate. |"
        self.assertEqual(self.scan(rows, strict=False), 1)
        with self.assertRaisesRegex(ValueError, "after a blank line"):
            inventory.classifications(self.inventory_report(rows.splitlines()[0] + "\n\n" + rows.splitlines()[1].strip()))

    def test_inventory_table_rejects_comments_and_fences(self):
        for extra in ("<!-- hidden row -->", "```md\n| `Editor` | Gap | hidden |\n```\n"):
            with self.subTest(extra=extra), self.assertRaisesRegex(ValueError, "comments and code fences"):
                inventory.classifications(self.inventory_report("| `Editor` | Partial | Pending. |\n" + extra))

    def test_router_hash_baseline_must_be_unique_in_reproduction_section(self):
        rows = "| `Editor` | Verified | [Evidence](example.md) |"
        self.report.write_text(
            self.inventory_report(rows) + "\n## Reproduce the inventory\n" +
            f"Router SHA-256 `{self.digest}`\nRouter SHA-256 `{self.digest}`\n", encoding="utf-8"
        )
        argv = ["spire_inventory.py", str(self.root), "--require-verified"]
        with patch.object(inventory, "ROOT", self.root), patch("sys.argv", argv), \
                contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(io.StringIO()):
            self.assertEqual(inventory.main(), 1)
        with patch.object(inventory, "ROOT", self.root):
            with self.assertRaisesRegex(ValueError, "Cannot find the Workflow inventory section"):
                inventory.classifications("## Workflow inventory\n| A | B | C |\n| --- | --- | --- |\n| `Editor` | Partial | Pending. |\n\n## Workflow inventory\n")

    def test_router_hash_normalizes_line_endings_and_reads_utf8(self):
        normalized = "// café\n" + "component: () => import('./Editor.vue')\n" * 2
        self.router.write_bytes(normalized.replace("\n", "\r\n").encode("utf-8"))
        self.digest = hashlib.sha256(normalized.encode("utf-8")).hexdigest()
        self.assertEqual(self.scan("| `Editor` | Verified | [Evidence](example.md) |"), 0)

    def test_rejects_missing_extra_repeated_and_unsubstantiated_entries(self):
        row = "| `Editor` | Verified | [Evidence](example.md) |"
        self.assertEqual(self.scan(""), 1)
        self.assertEqual(self.scan(row + "\n" + row), 1)
        self.assertEqual(self.scan(row.replace("Editor", "Editor, Other")), 1)
        with self.assertRaises(ValueError):
            inventory.classifications(self.inventory_report("| `Editor` | Verified | No evidence |"))

    def test_runtime_route_counts_reports_pairs_paths_and_methods(self):
        rows = ('[{"method": "POST", "path": "/routes"}, {"method": "GET", "path": "/items"},'
                ' {"method": "GET", "path": "/items"}]')
        self.assertEqual(inventory.runtime_route_counts(rows), (2, 2, {"GET": 2, "POST": 1}))
        self.assertEqual(list(inventory.runtime_route_counts(rows)[2]), ["GET", "POST"])

    def test_runtime_route_counts_ignores_only_the_exact_placeholder_method(self):
        rows = ('[{"method": "echo_route_not_found", "path": "/_echo"},'
                ' {"method": "echo_route_not_found_", "path": "/_echo"},'
                ' {"method": "GET", "path": "/items"}]')
        self.assertEqual(inventory.runtime_route_counts(rows), (2, 2, {"GET": 1, "echo_route_not_found_": 1}))
        self.assertEqual(inventory.runtime_route_counts("[]"), (0, 0, {}))

    def test_runtime_route_counts_rejects_malformed_rows(self):
        for rows in (
            '{"method": "GET", "path": "/items"}',
            '[["GET", "/items"]]',
            '[{"method": "GET"}]',
            '[{"method": 7, "path": "/items"}]',
            '[{"method": " ", "path": "/items"}]',
            '[{"method": "GET", "path": ""}]',
        ):
            with self.subTest(rows=rows), self.assertRaises(ValueError):
                inventory.runtime_route_counts(rows)

    def test_runtime_route_counts_rejects_invalid_json(self):
        with self.assertRaises(ValueError):
            inventory.runtime_route_counts('[{"method": "GET", "path": "/items"}')

    def test_runtime_routes_json_cli_prints_counts(self):
        routes = self.root / "runtime_routes.json"
        routes.write_text(
            '[{"method": "POST", "path": "/routes"}, {"method": "GET", "path": "/items"},'
            ' {"method": "GET", "path": "/items"}, {"method": "echo_route_not_found", "path": "/_echo"}]',
            encoding="utf-8",
        )
        argv = ["spire_inventory.py", str(self.root), "--runtime-routes-json", str(routes)]
        stdout = io.StringIO()
        with patch.object(inventory, "ROOT", self.root), patch("sys.argv", argv), \
                contextlib.redirect_stdout(stdout), contextlib.redirect_stderr(io.StringIO()):
            self.assertEqual(inventory.main(), 0)
        output = stdout.getvalue()
        self.assertIn("2 registered method/path pairs, 2 unique paths", output)
        self.assertIn("Method counts: GET 2, POST 1", output)

    def test_runtime_routes_json_cli_fails_clearly_without_traceback(self):
        routes = self.root / "runtime_routes.json"
        routes.write_text('[{"method": "GET", "path": "/items"', encoding="utf-8")
        argv = ["spire_inventory.py", str(self.root), "--runtime-routes-json", str(routes)]
        with patch.object(inventory, "ROOT", self.root), patch("sys.argv", argv):
            with self.assertRaisesRegex(SystemExit, "Invalid runtime route JSON"):
                inventory.main()
        argv = ["spire_inventory.py", str(self.root), "--runtime-routes-json", str(self.root / "missing.json")]
        with patch.object(inventory, "ROOT", self.root), patch("sys.argv", argv):
            with self.assertRaisesRegex(SystemExit, "Cannot read runtime route JSON"):
                inventory.main()

    def test_runtime_routes_json_does_not_bypass_required_verification(self):
        routes = self.root / "runtime_routes.json"
        routes.write_text('[{"method": "GET", "path": "/items"}]', encoding="utf-8")
        report = self.inventory_report("| `Editor` | Partial | Pending. |")
        report += "\n## Reproduce the inventory\n" + f"Router SHA-256 `{self.digest}`\n"
        self.report.write_text(report, encoding="utf-8")
        argv = ["spire_inventory.py", str(self.root), "--require-verified", "--runtime-routes-json", str(routes)]
        stdout = io.StringIO()
        with patch.object(inventory, "ROOT", self.root), patch("sys.argv", argv), \
                contextlib.redirect_stdout(stdout), contextlib.redirect_stderr(io.StringIO()):
            self.assertEqual(inventory.main(), 1)
        self.assertIn("1 registered method/path pairs, 1 unique paths", stdout.getvalue())


if __name__ == "__main__":
    unittest.main()
