#include "zone/addon_sql.h"

#include <algorithm>
#include <cctype>
#include <vector>

namespace hs {

namespace {

enum class Tok { Word, Quoted, Number, Punct, Placeholder };

struct Token {
	Tok type;
	std::string text;  // a Word as written (backticks taken off); upper-cased in `upper`
	std::string upper;
	bool backticked = false;
};

bool fail(std::string* why, std::string text)
{
	if (why) *why = std::move(text);
	return false;
}

std::string upper(std::string_view s)
{
	std::string out(s);
	for (auto& c : out) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
	return out;
}

bool word_char(char c)
{
	return std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '$';
}

bool tokenize(std::string_view sql, std::vector<Token>& out, std::string* why)
{
	std::size_t i = 0;
	while (i < sql.size()) {
		char c = sql[i];
		if (std::isspace(static_cast<unsigned char>(c))) {
			++i;
		} else if (c == '#' || (c == '-' && i + 1 < sql.size() && sql[i + 1] == '-') ||
		           (c == '/' && i + 1 < sql.size() && sql[i + 1] == '*')) {
			return fail(why, "comments are not allowed");
		} else if (c == '\'' || c == '"') {
			std::size_t j = i + 1;
			std::string text;
			for (;; ++j) {
				if (j >= sql.size()) return fail(why, "a quoted string does not end");
				if (sql[j] == '\\' && j + 1 < sql.size()) {
					text.push_back(sql[j + 1]);
					++j;
					continue;
				}
				if (sql[j] == c) {
					if (j + 1 < sql.size() && sql[j + 1] == c) { // '' inside ''
						text.push_back(c);
						++j;
						continue;
					}
					break;
				}
				text.push_back(sql[j]);
			}
			out.push_back({Tok::Quoted, text, {}});
			i = j + 1;
		} else if (c == '`') {
			std::size_t j = sql.find('`', i + 1);
			if (j == std::string_view::npos) return fail(why, "a quoted name does not end");
			std::string text(sql.substr(i + 1, j - i - 1));
			if (text.empty() || !std::all_of(text.begin(), text.end(), word_char)) return fail(why, "a quoted name holds other characters than letters, digits and '_'");
			out.push_back({Tok::Word, text, upper(text), true});
			i = j + 1;
		} else if (std::isdigit(static_cast<unsigned char>(c))) {
			std::size_t j = i;
			while (j < sql.size() && (std::isalnum(static_cast<unsigned char>(sql[j])) || sql[j] == '.')) ++j;
			out.push_back({Tok::Number, std::string(sql.substr(i, j - i)), {}});
			i = j;
		} else if (word_char(c)) {
			std::size_t j = i;
			while (j < sql.size() && word_char(sql[j])) ++j;
			std::string text(sql.substr(i, j - i));
			out.push_back({Tok::Word, text, upper(text)});
			i = j;
		} else if (c == '?') {
			out.push_back({Tok::Placeholder, "?", {}});
			++i;
		} else if (c == '@') {
			return fail(why, "variables are not allowed");
		} else if (c == ';') {
			// one statement: a ';' only at its end
			std::size_t j = i + 1;
			while (j < sql.size() && std::isspace(static_cast<unsigned char>(sql[j]))) ++j;
			if (j != sql.size()) return fail(why, "one statement at a time");
			i = j;
		} else {
			out.push_back({Tok::Punct, std::string(1, c), {}});
			++i;
		}
	}
	return true;
}

bool is_word(const std::vector<Token>& t, std::size_t i, std::string_view w)
{
	return i < t.size() && t[i].type == Tok::Word && !t[i].backticked && t[i].upper == w;
}

} // namespace

std::string AddonTablePrefix(std::string_view addon_name)
{
	std::string p = "addon_";
	for (char c : addon_name) {
		p.push_back(c == '-' ? '_' : static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
	}
	p.push_back('_');
	return p;
}

bool ExpandAddonTables(std::string_view sql, std::string_view prefix, std::string& out, std::string* why)
{
	out.clear();
	char quote = 0;
	for (std::size_t i = 0; i < sql.size(); ++i) {
		char c = sql[i];
		if (quote) {
			out.push_back(c);
			if (c == '\\' && i + 1 < sql.size()) {
				out.push_back(sql[++i]);
			} else if (c == quote) {
				quote = 0;
			}
			continue;
		}
		if (c == '\'' || c == '"') {
			quote = c;
			out.push_back(c);
			continue;
		}
		if (c != '{') {
			out.push_back(c);
			continue;
		}
		auto end = sql.find('}', i);
		if (end == std::string_view::npos) return fail(why, "a { has no }");
		auto name = sql.substr(i + 1, end - i - 1);
		if (name.empty() || name.size() > 48 ||
		    !std::all_of(name.begin(), name.end(), [](char x) { return (x >= 'a' && x <= 'z') || (x >= '0' && x <= '9') || x == '_'; }))
			return fail(why, "{" + std::string(name) + "} is not a table name (a-z, 0-9, _)");
		out += prefix;
		out += name;
		i = end;
	}
	return true;
}

bool AddonSqlAllowed(std::string_view sql, std::string_view prefix, std::string* why)
{
	std::vector<Token> t;
	if (!tokenize(sql, t, why)) return false;
	if (t.empty()) return fail(why, "no statement");
	if (t[0].type != Tok::Word) return fail(why, "a statement starts with a keyword");

	static const char* const forbidden[] = {
		"OUTFILE", "DUMPFILE", "LOAD_FILE", "INFILE", "INFORMATION_SCHEMA", "PERFORMANCE_SCHEMA", "MYSQL", "GRANT",
		"REVOKE", "LOCK", "UNLOCK", "HANDLER", "CALL", "PREPARE", "EXECUTE", "DEALLOCATE", "SLEEP", "BENCHMARK",
		"TRIGGER", "PROCEDURE", "FUNCTION", "EVENT", "VIEW", "DATABASE", "SCHEMA", "USER", "SHUTDOWN", "KILL",
		"RENAME", "TRUNCATE"};
	for (const auto& tok : t) {
		if (tok.type != Tok::Word || tok.backticked) continue;
		for (const char* f : forbidden) {
			if (tok.upper == f) return fail(why, tok.text + " is not allowed");
		}
	}

	const std::string& verb = t[0].upper;
	bool index_statement = false;
	if (verb == "CREATE" || verb == "DROP") {
		std::size_t k = 1;
		if (is_word(t, k, "UNIQUE")) ++k;
		if (is_word(t, k, "INDEX")) {
			index_statement = true;
		} else if (!is_word(t, k, "TABLE") && !(is_word(t, k, "TEMPORARY") && is_word(t, k + 1, "TABLE"))) {
			return fail(why, verb + " only makes or drops a table or an index");
		}
	} else if (verb == "ALTER") {
		if (!is_word(t, 1, "TABLE")) return fail(why, "ALTER only alters a table");
	} else if (verb != "SELECT" && verb != "INSERT" && verb != "UPDATE" && verb != "DELETE" && verb != "REPLACE") {
		return fail(why, verb + " is not a statement an add-on may run");
	}

	// The table at t[k]: the add-on's, not another database's.
	auto check_table = [&](std::size_t k) -> bool {
		if (k >= t.size() || t[k].type != Tok::Word) return fail(why, "a table name is missing");
		if (k + 1 < t.size() && t[k + 1].type == Tok::Punct && t[k + 1].text == ".") return fail(why, "another database's tables are not the add-on's");
		std::string name = t[k].text;
		std::string lower = name;
		for (auto& c : lower) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
		if (lower.size() <= prefix.size() || lower.compare(0, prefix.size(), prefix) != 0)
			return fail(why, "table " + name + " is not the add-on's (its tables start " + std::string(prefix) + ")");
		return true;
	};
	auto skip_if_exists = [&](std::size_t k) {
		if (is_word(t, k, "IF")) {
			++k;
			if (is_word(t, k, "NOT")) ++k;
			if (is_word(t, k, "EXISTS")) ++k;
		}
		return k;
	};

	// A list of tables, a [AS] x, b [AS] y ... (FROM, USING, a multi-table UPDATE): each of them. A subquery's "("
	// ends it; the subquery's own FROM is checked as it comes.
	auto check_list = [&](std::size_t k) -> bool {
		static const char* const ends[] = {"WHERE", "JOIN", "LEFT", "RIGHT", "INNER", "CROSS", "NATURAL",
		                                   "STRAIGHT_JOIN", "GROUP", "ORDER", "LIMIT", "HAVING", "UNION", "FOR",
		                                   "ON", "USING", "WINDOW", "SET", "LOCK"};
		auto ends_list = [&](const Token& tok) {
			if (tok.backticked) return false;
			for (const char* e : ends)
				if (tok.upper == e) return true;
			return false;
		};
		while (k < t.size()) {
			if (t[k].type == Tok::Punct && t[k].text == "(") return true;
			if (!check_table(k)) return false;
			++k;
			if (is_word(t, k, "AS")) ++k;
			if (k < t.size() && t[k].type == Tok::Word && !ends_list(t[k])) ++k; // an alias
			if (k < t.size() && t[k].type == Tok::Punct && t[k].text == ",") {
				++k;
				continue;
			}
			return true;
		}
		return true;
	};

	int depth = 0;
	for (std::size_t i = 0; i < t.size(); ++i) {
		if (t[i].type == Tok::Punct) {
			if (t[i].text == "(") ++depth;
			if (t[i].text == ")") --depth;
			continue;
		}
		if (t[i].type != Tok::Word || t[i].backticked) continue;
		const std::string& w = t[i].upper;
		if (w == "FROM" || (w == "USING" && !(i + 1 < t.size() && t[i + 1].type == Tok::Punct))) {
			if (!check_list(i + 1)) return false;
		} else if (w == "JOIN" || w == "STRAIGHT_JOIN" || w == "INTO") {
			if (i + 1 < t.size() && t[i + 1].type == Tok::Punct && t[i + 1].text == "(") continue;
			if (!check_table(i + 1)) return false;
		} else if (w == "UPDATE" && i == 0) {
			std::size_t k = 1;
			if (is_word(t, k, "LOW_PRIORITY")) ++k;
			if (is_word(t, k, "IGNORE")) ++k;
			if (!check_list(k)) return false;
		} else if (w == "TABLE") {
			if (!check_table(skip_if_exists(i + 1))) return false;
		} else if (w == "ON" && index_statement) {
			if (!check_table(i + 1)) return false;
		} else if (w == "REFERENCES") {
			if (!check_table(i + 1)) return false;
		}
	}
	if (depth != 0) return fail(why, "brackets do not pair");
	return true;
}

} // namespace hs
