#pragma once

#include "hs-control/jobs.h"

#include <condition_variable>
#include <chrono>
#include <cstdint>
#include <map>
#include <mutex>
#include <string>
#include <thread>

namespace hs::control {

struct BackupExportRequest {
	std::string source = "database"; // database, quests or maps
	bool all_tables = false;
	bool content = false;
	bool player = false;
	bool bots = false;
	bool state = false;
	bool system = false;
	bool login = false;
	bool compress = true;
};

struct BackupExportChunk {
	bool ok = false;
	int status = 404;
	std::string error;
	std::string body;
	std::string filename;
	uint64_t size = 0;
	uint64_t next = 0;
};

// Invokes world database:dump as a supervised child and serves its artifact in authenticated, bounded chunks.
class BackupExport {
public:
	BackupExport(Jobs& jobs, std::string server_dir, std::string world_for_tests = {});
	~BackupExport();
	BackupExport(const BackupExport&) = delete;
	BackupExport& operator=(const BackupExport&) = delete;

	uint64_t Start(uint32_t owner_id, const std::string& owner_name, const BackupExportRequest& request,
	               std::string& error);
	uint64_t StartArchive(uint32_t owner_id, const std::string& owner_name, const std::string& source,
	                      std::string& error);
	BackupExportChunk ReadChunk(uint64_t job_id, uint64_t offset, uint32_t caller_id, bool audit_read);
	bool Cancel(uint64_t job_id, uint32_t owner_id);

private:
	struct Artifact {
		std::string directory;
		std::string path;
		std::string extension;
		uint32_t owner_id = 0;
		uint64_t size = 0;
		std::chrono::steady_clock::time_point expires_at;
		std::string source;
	};

	void WorkerLoop();
	void Execute(uint64_t id, uint32_t owner_id, BackupExportRequest request);
	void CancelChild();

	Jobs& m_jobs;
	std::string m_server_dir;
	std::string m_world_for_tests;
	std::mutex m_mutex;
	std::condition_variable m_cv;
	std::thread m_worker;
	bool m_stopping = false;
	bool m_cancel = false;
	uint64_t m_job = 0;
	uint32_t m_owner = 0;
	BackupExportRequest m_request;
	std::map<uint64_t, Artifact> m_artifacts;
#ifndef _WINDOWS
	int m_child_pid = -1;
	int m_child_pgid = -1;
#endif
};

} // namespace hs::control
