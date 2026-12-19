#pragma once

// The zone's resume metrics (docs/server/client-resume.md 18, slice C5-8; the counters and their JSON are
// common/hailstone/resume_metrics.h). One set per zone thread, counted from the zone's boot (Zone::Bootup resets them,
// and Zone::Shutdown sends world the unloaded report and resets them), so a thread that boots another zone (the old
// process mode with Zone:KillProcessOnDynamicShutdown false) never reports the previous zone's counts as its own.
// Where each counter is bumped:
//   offers        HsResumeOffer::Send, when the offer is queued (zone/hailstone_resume_offer.cpp)
//   hellos        HsResumeAcceptor::Answer: every hello the gate saw (step-1 drops apart), by flag
//   accepted      HsResumeAcceptor::Answer: an attach (A1, A2) or a placeholder's accepted-ready
//   refused       HsResumeAcceptor::Answer (a hello's refusal, an attach that lost its case) and HsResync::HandleRequest
//                 (reason 8 on a live stream)
//   resyncs       Client::SendResync, at the bracket's end, with its records and bytes (Client's resync byte count)
//   holds         Client::HoldLinkDeadForResume (held) and Client::ProcessResumeHold (ran out)
//   buffer        BufferedStream's loss hook, set where a Client makes its buffer (zone/client_placeholder.cpp)
//   silence       Client::AttachResume, after the bracket: now less the client's last datagram on the old stream
// WorldServer::Process sends the report (HsCluster op resume.metrics) at most every kMetricsIntervalMs after a change,
// at least every kMetricsHeartbeatMs without one, and again after each accepted world.hello (a new world keeps
// nothing); only to a world whose world.hello says it takes them (resume_metrics).

#include "common/hailstone/resume_metrics.h"
#include "common/types.h"

namespace HsResumeMetrics {

hs::resume::Metrics& Get();
int64                Since(); // unix time this zone thread started counting (its zone's boot)
// Zero the counters and start counting now (a zone boots, or went to sleep on this thread).
void Reset();

// BufferedStream::OnLoss's function: a trim (false) or an overflow (true).
void BufferLoss(bool overflow);

// The report for world (common/hailstone/resume_metrics.h ZoneReportJson), now.
nlohmann::json ReportJson();

} // namespace HsResumeMetrics
