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
#include "database_dump_service.h"

#include "common/reentrant.h"
#include "common/database/db_roles.h"
#include "common/database_schema.h"
#include "common/eqemu_config.h"
#include "common/eqemu_logsys.h"
#include "common/file.h"
#include "common/process/process.h"
#include "common/strings.h"
#include "common/termcolor/rang.hpp"

#include <ctime>
#include <filesystem>
#include <iterator>
#include <map>
#include <set>
#include <string>

#ifndef _WINDOWS
#include <cerrno>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif


#define DATABASE_DUMP_PATH "backups/"

/**
 * @return bool
 */
bool DatabaseDumpService::IsMySQLInstalled()
{
	std::string version_output = GetMySQLVersion();

	// MariaDB can print its native executable name through the mysql alias.
	const bool client = version_output.find("mysql") != std::string::npos ||
	                    version_output.find("mariadb") != std::string::npos;
	return client && (version_output.find(" Ver ") != std::string::npos ||
	                  version_output.find(" from ") != std::string::npos);
}

/**
 * Linux
 * @return bool
 */
bool DatabaseDumpService::IsTarAvailable()
{
	std::string version_output = Process::execute("tar --version");

	return version_output.find("GNU tar") != std::string::npos;
}

/**
 * Windows
 * @return bool
 */
bool DatabaseDumpService::Is7ZipAvailable()
{
	std::string version_output = Process::execute("7z --help");

	return version_output.find("7-Zip") != std::string::npos;
}

/**
 * @return
 */
bool DatabaseDumpService::HasCompressionBinary()
{
	return IsTarAvailable() || Is7ZipAvailable();
}

/**
 * @return
 */
std::string DatabaseDumpService::GetMySQLVersion()
{
	std::string version_output = Process::execute("mysql --version");

	return Strings::Trim(version_output);
}

std::string GetCredentialsFilePath(const std::string& dump_path)
{
	return (std::filesystem::path(dump_path) / "login.my.cnf").string();
}

// Process::execute runs through a shell. Every value that can come from configuration or a caller-provided dump path
// must be one quoted shell word before it is interpolated into a command.
std::string ShellQuote(const std::string& value)
{
	std::string out = "'";
	for (const char c : value) {
		if (c == '\'') out += "'\\''";
		else out += c;
	}
	out += "'";
	return out;
}

/**
 * @return
 */
std::string DatabaseDumpService::GetBaseMySQLDumpCommand()
{
	auto config = EQEmuConfig::get();
	if (IsDumpContentTables() && !config->ContentDbHost.empty()) {
		return fmt::format(
			"mysqldump --defaults-extra-file={} {}",
			ShellQuote(GetCredentialsFilePath(GetSetDumpPath())),
			ShellQuote(config->ContentDbName)
		);
	};

	return fmt::format(
		"mysqldump --defaults-extra-file={} {}",
		ShellQuote(GetCredentialsFilePath(GetSetDumpPath())),
		ShellQuote(config->DatabaseDB)
	);
}

std::string DatabaseDumpService::GetPlayerTablesList()
{
	return Strings::Join(DatabaseSchema::GetPlayerTables(), " ");
}

std::string DatabaseDumpService::GetBotTablesList()
{
	return Strings::Join(DatabaseSchema::GetBotTables(), " ");
}

std::string DatabaseDumpService::GetMercTablesList()
{
	return Strings::Join(DatabaseSchema::GetMercTables(), " ");
}

std::string DatabaseDumpService::GetLoginTableList()
{
	return Strings::Join(DatabaseSchema::GetLoginTables(), " ");
}

std::string DatabaseDumpService::GetSystemTablesList()
{
	auto system_tables  = DatabaseSchema::GetServerTables();
	auto version_tables = DatabaseSchema::GetVersionTables();

	system_tables.insert(
		std::end(system_tables),
		std::begin(version_tables),
		std::end(version_tables)
	);

	return Strings::Join(system_tables, " ");
}

std::string DatabaseDumpService::GetStateTablesList()
{
	return Strings::Join(DatabaseSchema::GetStateTables(), " ");
}

std::string DatabaseDumpService::GetContentTablesList()
{
	return Strings::Join(DatabaseSchema::GetContentTables(), " ");
}

/**
 * @return
 */
std::string GetDumpDate()
{

	time_t    now = time(nullptr);
	struct tm time_struct{};
	char      buf[80];
	time_struct = hs::LocalTime(now);
	strftime(buf, sizeof(buf), "%Y-%m-%d", &time_struct);

	std::string time = buf;

	return time;
}

/**
 * @return
 */
std::string DatabaseDumpService::GetSetDumpPath()
{
	return !GetDumpPath().empty() ? GetDumpPath() : DATABASE_DUMP_PATH;
}
/**
 * @return
 */
std::string DatabaseDumpService::GetDumpFileNameWithPath()
{
	return GetSetDumpPath() + GetDumpFileName();
}

void DatabaseDumpService::DatabaseDump()
{
	// hailstorm: the log settings as the caller had them, put back after the dump. Falling back to the defaults here
	// (as upstream does) turned off every file category, so world, which backs up before its boot migrations and
	// opens its log file after them (world_boot.cpp), wrote no log file at all after a boot with migrations. The
	// guard puts them back on every return; a dump to the console keeps its console silenced, as upstream does.
	EQEmuLogSys::SettingsGuard log_settings(EQEmuLogSys::Instance());

	if (!IsMySQLInstalled()) {
		LogError("MySQL is not installed; Please check your PATH for a valid MySQL installation");
		return;
	}

	if (IsDumpDropTableSyntaxOnly()) {
		SetDumpOutputToConsole(true);
	}

	if (IsDumpOutputToConsole()) {
		log_settings.Dismiss();
		EQEmuLogSys::Instance()->SilenceConsoleLogging();
	}

	LogInfo("MySQL installed [{}]", GetMySQLVersion());

	SetDumpFileName(EQEmuConfig::get()->DatabaseDB + '-' + GetDumpDate());

	auto config = EQEmuConfig::get();

	LogInfo(
		"Database [{}] Host [{}] Username [{}]",
		config->DatabaseDB,
		config->DatabaseHost,
		config->DatabaseUsername
	);

	std::string options = "--allow-keywords --extended-insert --max-allowed-packet=1G --net-buffer-length=32704";
	if (IsDumpWithNoData()) {
		options += " --no-data";
	}

	if (!IsDumpTableLock()) {
		options += " --skip-lock-tables";
	}

	std::string tables_to_dump;
	std::string dump_descriptor;

	if (!IsDumpAllTables()) {
		if (IsDumpPlayerTables()) {
			tables_to_dump += GetPlayerTablesList() + " ";
			dump_descriptor += "-player";
		}

		if (IsDumpBotTables()) {
			tables_to_dump += GetBotTablesList() + " ";
			dump_descriptor += "-bots";
		}

		if (IsDumpMercTables()) {
			tables_to_dump += GetMercTablesList() + " ";
			dump_descriptor += "-mercs";
		}

		if (IsDumpSystemTables()) {
			tables_to_dump += GetSystemTablesList() + " ";
			dump_descriptor += "-system";
		}

		if (IsDumpStateTables()) {
			tables_to_dump += GetStateTablesList() + " ";
			dump_descriptor += "-state";
		}

		if (IsDumpContentTables()) {
			tables_to_dump += GetContentTablesList() + " ";
			dump_descriptor += "-content";
		}

		if (IsDumpLoginServerTables()) {
			tables_to_dump += GetLoginTableList() + " ";
			dump_descriptor += "-login";
		}
	}

	if (IsDumpStaticInstanceData()) {
		tables_to_dump += "instance_list";
		options += " --no-create-info --where=\"instance_list.is_global > 0 and instance_list.never_expires > 0\"";
	}

	if (!dump_descriptor.empty()) {
		SetDumpFileName(GetDumpFileName() + dump_descriptor);
	}

	/**
	 * If we are dumping to stdout then we don't generate a file
	 */
	std::string pipe_file;
	if (!IsDumpOutputToConsole()) {
		pipe_file = fmt::format(" > {}", ShellQuote(GetDumpFileNameWithPath() + ".sql"));
	}

	if (!File::Exists(GetSetDumpPath())) {
		File::Makedir(GetSetDumpPath());
	}

	if (IsDumpDropTableSyntaxOnly()) {
		std::vector<std::string> tables = Strings::Split(tables_to_dump, ' ');

		for (auto &table: tables) {
			std::cout << "DROP TABLE IF EXISTS `" << table << "`;" << std::endl;
		}

		if (tables_to_dump.empty()) {
			std::cerr << "No tables were specified" << std::endl;
		}

		return;
	}
	else {
		// A split server (common/database/db_roles.h): the runtime and logs tables are dumped from their own
		// schemas, after the player schema's, each after a USE line, into the same file.
		std::map<std::string, std::vector<std::string>> by_schema;
		std::string main_tables = tables_to_dump;
		const bool content_only = IsDumpContentTables() && !EQEmuConfig::get()->ContentDbHost.empty();
		if (hs::db::Split() && !content_only) {
			const bool everything = Strings::Trim(tables_to_dump).empty();
			std::vector<std::string> kept;
			for (const auto& t : Strings::Split(Strings::Trim(tables_to_dump), ' ')) {
				if (t.empty()) continue;
				const auto& schema = hs::db::Schema(hs::db::TableRole(t));
				if (schema.empty()) kept.push_back(t);
				else by_schema[schema].push_back(t);
			}
			if (everything) {
				for (const auto role : {hs::db::Role::Runtime, hs::db::Role::Logs}) {
					if (hs::db::Schema(role).empty()) continue;
					for (const auto& t : hs::db::RoleTables(role)) by_schema[hs::db::Schema(role)].push_back(t);
				}
			}
			main_tables = Strings::Join(kept, " ");
			if (!everything && kept.empty()) main_tables = "-"; // nothing left for the player schema
		}

		if (!BuildCredentialsFile()) {
			LogError("Could not create a private database dump credentials file");
			return;
		}
		// A role table may not exist yet (hs_admin_sessions and hs_audit_log are made by hs-control when it first
		// starts): mysqldump stops at a named table it cannot find, so only the schema's existing tables are named.
		// When the list cannot be read, the names stay and mysqldump reports the problem.
		for (auto it = by_schema.begin(); it != by_schema.end();) {
			const auto query = fmt::format(
				"SELECT TABLE_NAME FROM information_schema.TABLES WHERE TABLE_SCHEMA = '{}'", Strings::Escape(it->first));
			const auto listing = Process::execute(fmt::format(
				"mysql --defaults-extra-file={} -N -B -e {}",
				ShellQuote(GetCredentialsFilePath(GetSetDumpPath())), ShellQuote(query)));
			std::set<std::string> present;
			for (auto line : Strings::Split(listing, '\n')) {
				const auto name = Strings::Trim(line);
				if (!name.empty()) present.insert(name);
			}
			if (present.empty() || Strings::Contains(listing, "ERROR")) {
				++it;
				continue;
			}
			std::vector<std::string> existing;
			for (const auto& t : it->second) {
				if (present.count(t)) existing.push_back(t);
				else LogInfo("Schema [{}] has no table [{}] yet: not dumped", it->first, t);
			}
			if (existing.empty()) {
				it = by_schema.erase(it);
				continue;
			}
			it->second = std::move(existing);
			++it;
		}
		LogInfo("This can take a few minutes depending on the size of your database");
		LogInfo("LOADING... PLEASE WAIT...");
		const std::string append = pipe_file.empty() ? "" : " >" + pipe_file.substr(1); // " >> file"
		bool written = false;
		if (main_tables != "-") {
			const auto execute_command = fmt::format("{} {} {} {}", GetBaseMySQLDumpCommand(), options, main_tables, pipe_file);
			LogInfo("Backing up database [{}]", execute_command);
			std::string execution_result = Process::execute(execute_command);
			if (!execution_result.empty() && IsDumpOutputToConsole()) {
				std::cout << execution_result;
			}
			written = true;
		}
		for (const auto& [schema, tables] : by_schema) {
			const std::string out = written ? append : pipe_file;
			const auto use_line = fmt::format("CREATE DATABASE IF NOT EXISTS `{0}`; USE `{0}`;", schema);
			if (IsDumpOutputToConsole()) {
				std::cout << use_line << std::endl;
			} else {
				Process::execute(fmt::format("printf '%s\\n' {} {}", ShellQuote(use_line), out));
				written = true;
			}
			const auto execute_command = fmt::format(
				"mysqldump --defaults-extra-file={} {} {} {} {}",
				ShellQuote(GetCredentialsFilePath(GetSetDumpPath())), options, schema,
				Strings::Join(tables, " "), written ? append : out);
			LogInfo("Backing up schema [{}] [{}]", schema, execute_command);
			std::string execution_result = Process::execute(execute_command);
			if (!execution_result.empty() && IsDumpOutputToConsole()) {
				std::cout << execution_result;
			}
			written = true;
		}
	}

	log_settings.Restore();

	if (!pipe_file.empty()) {
		std::string file = fmt::format("{}.sql", GetDumpFileNameWithPath());
		auto        r    = File::GetContents(file);
		if (!r.error.empty()) {
			LogError("{}", r.error);
		}

		for (auto &line: Strings::Split(r.contents, "\n")) {
			if (Strings::Contains(line, "mysqldump:")) {
				LogError("{}", line);
				LogError("Database dump failed. Correct the error before continuing or trying again");
				LogError("This is to prevent data loss on behalf of the server operator");
				RemoveSqlBackup();
				std::exit(1);
			}
		}
	}

	if (!tables_to_dump.empty()) {
		LogInfo("Dumping Tables [{}]", Strings::Trim(tables_to_dump));
	}

	LogInfo("Database dump created at [{}.sql]", GetDumpFileNameWithPath());
	if (IsDumpWithCompression() && !IsDumpOutputToConsole()) {
		if (HasCompressionBinary()) {
			LogInfo("Compression requested. Compressing dump [{}.sql]", GetDumpFileNameWithPath());

			if (IsTarAvailable()) {
				Process::execute(
					fmt::format(
						"tar -zcvf {} -C {} {}",
						ShellQuote(GetDumpFileNameWithPath() + ".tar.gz"),
						ShellQuote(GetSetDumpPath()),
						ShellQuote(GetDumpFileName() + ".sql")
					)
				);
				LogInfo("Compressed dump created at [{}.tar.gz]", GetDumpFileNameWithPath());
				RemoveSqlBackup();
			}
			else if (Is7ZipAvailable()) {
				Process::execute(
					fmt::format(
						"7z a -t7z {} {}",
						ShellQuote(GetDumpFileNameWithPath() + ".zip"),
						ShellQuote(GetDumpFileNameWithPath() + ".sql")
					)
				);
				LogInfo("Compressed dump created at [{}.zip]", GetDumpFileNameWithPath());
				RemoveSqlBackup();
			}
			else {
				LogInfo("Compression requested, but no available compression binary was found");
			}
		}
		else {
			LogWarning("Compression requested but binary not found... Skipping...");
		}
	}

	RemoveCredentialsFile();

//	LogDebug("[{}] dump-to-console", IsDumpOutputToConsole());
//	LogDebug("[{}] dump-path", GetSetDumpPath());
//	LogDebug("[{}] compression", (IsDumpWithCompression() ? "true" : "false"));
//	LogDebug("[{}] has-compression-binary", (HasCompressionBinary() ? "true" : "false"));
//	LogDebug("[{}] content", (IsDumpContentTables() ? "true" : "false"));
//	LogDebug("[{}] no-data", (IsDumpWithNoData() ? "true" : "false"));
//	LogDebug("[{}] login", (IsDumpLoginServerTables() ? "true" : "false"));
//	LogDebug("[{}] player", (IsDumpPlayerTables() ? "true" : "false"));
//	LogDebug("[{}] system", (IsDumpSystemTables() ? "true" : "false"));
//	LogDebug("[{}] bot", (IsDumpBotTables() ? "true" : "false"));
}

bool DatabaseDumpService::IsDumpSystemTables() const
{
	return dump_system_tables;
}

void DatabaseDumpService::SetDumpSystemTables(bool dump_system_tables)
{
	DatabaseDumpService::dump_system_tables = dump_system_tables;
}

bool DatabaseDumpService::IsDumpContentTables() const
{
	return dump_content_tables;
}

void DatabaseDumpService::SetDumpContentTables(bool dump_content_tables)
{
	DatabaseDumpService::dump_content_tables = dump_content_tables;
}

bool DatabaseDumpService::IsDumpPlayerTables() const
{
	return dump_player_tables;
}

void DatabaseDumpService::SetDumpPlayerTables(bool dump_player_tables)
{
	DatabaseDumpService::dump_player_tables = dump_player_tables;
}

bool DatabaseDumpService::IsDumpLoginServerTables() const
{
	return dump_login_server_tables;
}

void DatabaseDumpService::SetDumpLoginServerTables(bool dump_login_server_tables)
{
	DatabaseDumpService::dump_login_server_tables = dump_login_server_tables;
}

bool DatabaseDumpService::IsDumpWithNoData() const
{
	return dump_with_no_data;
}

void DatabaseDumpService::SetDumpWithNoData(bool dump_with_no_data)
{
	DatabaseDumpService::dump_with_no_data = dump_with_no_data;
}

bool DatabaseDumpService::IsDumpAllTables() const
{
	return dump_all_tables;
}

void DatabaseDumpService::SetDumpAllTables(bool dump_all_tables)
{
	DatabaseDumpService::dump_all_tables = dump_all_tables;
}

bool DatabaseDumpService::IsDumpTableLock() const
{
	return dump_table_lock;
}

void DatabaseDumpService::SetDumpTableLock(bool dump_table_lock)
{
	DatabaseDumpService::dump_table_lock = dump_table_lock;
}

bool DatabaseDumpService::IsDumpWithCompression() const
{
	return dump_with_compression;
}

void DatabaseDumpService::SetDumpWithCompression(bool dump_with_compression)
{
	DatabaseDumpService::dump_with_compression = dump_with_compression;
}

const std::string &DatabaseDumpService::GetDumpPath() const
{
	return dump_path;
}

void DatabaseDumpService::SetDumpPath(const std::string &dump_path)
{
	DatabaseDumpService::dump_path = dump_path;
}

void DatabaseDumpService::SetDumpFileName(const std::string &dump_file_name)
{
	DatabaseDumpService::dump_file_name = dump_file_name;
}

const std::string &DatabaseDumpService::GetDumpFileName() const
{
	return dump_file_name;
}

bool DatabaseDumpService::IsDumpOutputToConsole() const
{
	return dump_output_to_console;
}

void DatabaseDumpService::SetDumpOutputToConsole(bool dump_output_to_console)
{
	DatabaseDumpService::dump_output_to_console = dump_output_to_console;
}

bool DatabaseDumpService::IsDumpDropTableSyntaxOnly() const
{
	return dump_drop_table_syntax_only;
}

void DatabaseDumpService::SetDumpDropTableSyntaxOnly(bool dump_drop_table_syntax_only)
{
	DatabaseDumpService::dump_drop_table_syntax_only = dump_drop_table_syntax_only;
}

bool DatabaseDumpService::IsDumpStateTables() const
{
	return dump_state_tables;
}

void DatabaseDumpService::SetDumpStateTables(bool dump_state_tables)
{
	DatabaseDumpService::dump_state_tables = dump_state_tables;
}

bool DatabaseDumpService::IsDumpBotTables() const
{
	return dump_bot_tables;
}

void DatabaseDumpService::SetDumpBotTables(bool dump_bot_tables)
{
	DatabaseDumpService::dump_bot_tables = dump_bot_tables;
}

bool DatabaseDumpService::IsDumpMercTables() const
{
	return dump_merc_tables;
}

void DatabaseDumpService::SetDumpMercTables(bool dump_merc_tables)
{
	DatabaseDumpService::dump_merc_tables = dump_merc_tables;
}

void DatabaseDumpService::RemoveSqlBackup()
{
	std::string file = fmt::format("{}.sql", GetDumpFileNameWithPath());
	if (File::Exists(file)) {
		try {
			std::filesystem::remove(file);
		}
		catch (std::exception &e) {
			LogError("std::filesystem::remove err [{}]", e.what());
		}
	}

	RemoveCredentialsFile();
}

bool DatabaseDumpService::BuildCredentialsFile()
{
	auto config = EQEmuConfig::get();
	const bool content = IsDumpContentTables() && !config->ContentDbHost.empty();
	const auto& user = content ? config->ContentDbUsername : config->DatabaseUsername;
	const auto& password = content ? config->ContentDbPassword : config->DatabasePassword;
	const auto& host = content ? config->ContentDbHost : config->DatabaseHost;
	const auto port = content ? config->ContentDbPort : config->DatabasePort;
	const auto invalid_field = [](const std::string& value) {
		return value.find_first_of("\r\n") != std::string::npos || value.find('\0') != std::string::npos;
	};
	if (invalid_field(user) || invalid_field(password) || invalid_field(host)) return false;
	std::string credentials;
	// [client], not [mysqldump]: the mysql client reads the file too (the role-table listing before a split dump), and
	// it ignores a [mysqldump] group, so it could not connect and every listed table was named whether it existed or
	// not (a table a migration is about to make stopped the dump before the migration ran).
	credentials = fmt::format("[client]\nuser={}\npassword={}\nhost={}\nport={}\ndefault-character-set=utf8\n",
		user, password, host, port);

#ifndef _WINDOWS
	// Never follow or truncate an existing path: a stale credentials file after a crash must be handled explicitly.
	const auto credentials_file = GetCredentialsFilePath(GetSetDumpPath());
	const int fd = ::open(credentials_file.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
	if (fd < 0) return false;
	struct stat info{};
	bool ok = ::fstat(fd, &info) == 0 && S_ISREG(info.st_mode) && info.st_nlink == 1 && ::fchmod(fd, 0600) == 0;
	size_t offset = 0;
	while (ok && offset < credentials.size()) {
		const auto n = ::write(fd, credentials.data() + offset, credentials.size() - offset);
		if (n > 0) offset += static_cast<size_t>(n);
		else if (n < 0 && errno == EINTR) continue;
		else ok = false;
	}
	if (::close(fd) != 0) ok = false;
	if (!ok) std::filesystem::remove(credentials_file);
	return ok;
#else
	const auto credentials_file = GetCredentialsFilePath(GetSetDumpPath());
	if (std::filesystem::exists(credentials_file)) return false;
	std::ofstream out(credentials_file, std::ios::binary | std::ios::trunc);
	if (!out) return false;
	out.write(credentials.data(), static_cast<std::streamsize>(credentials.size()));
	out.close();
	if (!out) {
		std::filesystem::remove(credentials_file);
		return false;
	}
	std::error_code ec;
	std::filesystem::permissions(credentials_file,
		std::filesystem::perms::owner_read | std::filesystem::perms::owner_write,
		std::filesystem::perm_options::replace, ec);
	return !ec;
#endif
}

void DatabaseDumpService::RemoveCredentialsFile()
{
	const auto credentials_file = GetCredentialsFilePath(GetSetDumpPath());
	if (File::Exists(credentials_file)) {
		try {
			std::filesystem::remove(credentials_file);
		}
		catch (std::exception &e) {
			LogError("std::filesystem::remove err [{}]", e.what());
		}
	}
}

bool DatabaseDumpService::IsDumpStaticInstanceData()
{
	return dump_static_instance_data;
}

void DatabaseDumpService::SetDumpStaticInstanceData(bool b)
{
	dump_static_instance_data = b;
}
