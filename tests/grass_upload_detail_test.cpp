#include "Diagnostics/GrassUploadDetailJson.h"
#include <stdexcept>
#include <thread>

int main()
{
	namespace D = CSX::ProfilerRecording::GrassUploadDetail;
	const auto require = [](bool value) { if (!value) throw std::runtime_error("Grass upload diagnostics contract failed"); };
	D::UploadProbe<false> idle(7, 4096);
	idle.Visit();
	idle.Dirty(4096);
	idle.Planned(4096, true);
	idle.Submitted(4096);
	idle.Deferred();
	idle.Finish();
	D::Publish(7);
	require(!D::Latest());
	D::SetEnabled(true);
	{
		D::RebuildProbe<true> rebuild(7, 3);
		rebuild.Record(D::Reuse::Exact, 100, 100, 16);
		rebuild.Record(D::Reuse::Prefix, 200, 20, 16);
		rebuild.Record(D::Reuse::Unmatched, 50, 0, 32);
		D::UploadProbe<true> upload(7, 4096);
		upload.Visit();
		upload.Dirty(4480);
		upload.Group();
		upload.Planned(2048, true);
		upload.Planned(2048, true);
		upload.Step(D::Phase::Map);
		upload.Mapped(0, true);
		upload.Step(D::Phase::CpuCopy);
		upload.Staged(4096);
		upload.Step(D::Phase::Unmap);
		upload.Step(D::Phase::SubmitCopies);
		upload.Submitted(4096);
		upload.Step(D::Phase::Commit);
		upload.BucketCompleted();
		upload.Finish();
	}
	std::thread other([&] { D::UploadProbe<true> ignored(7, 4096); });
	other.join();
	D::Publish(7);
	auto first = D::Latest();
	auto json = D::ToJson(first);
	require(first && first->otherThreadObservations == 1 && first->uploadCount == 1);
	require(json["preservedBytes"] == 1920 && json["dirtyBytesAfterReuse"] == 2880 && json["unmatchedBytesUpperBound"] == 1600);
	require(json["dirtyRebuiltBuckets"] == 2 && json["reuseExamples"][2]["strideBytes"].is_null());
	require(json["uploads"][0]["plannedCpuBytes"] == 4096 && json["uploads"][0]["stagedBytes"] == 4096 && json["uploads"][0]["mapResult"] == 0);
	require(json["uploads"][0]["plannedCopies"] == 2 && json["uploads"][0]["copyCommands"] == 1);
	require(json["uploads"][0]["submittedBytes"] == 4096 && json["uploads"][0]["completedNormally"] == true);
	require(json["uploads"][0]["timing"]["gpu"]["inclusiveMs"].is_null());
	D::Publish(8);
	require(D::Latest()->uploadCount == 0 && first->uploadCount == 1);
	for (std::size_t i = 0; i <= D::MaximumUploads; ++i) {
		D::UploadProbe<true> partial(9, 32);
		partial.Submitted(16);
	}
	D::RebuildProbe<true> many(9, D::MaximumReuseExamples + 1);
	for (std::size_t i = 0; i <= D::MaximumReuseExamples; ++i) many.Record(D::Reuse::Prefix, 10, 0, 16);
	D::Publish(9);
	auto bounded = D::Latest();
	require(bounded->uploadCount == D::MaximumUploads && bounded->omittedUploads == 1);
	require(!bounded->uploads[0].completed && bounded->uploads[0].submittedBytes == 16);
	require(bounded->uploads[0].interruptedPhase == D::Phase::Plan);
	require(bounded->omittedReuseExamples == 1 && bounded->zeroPrefixBuckets == D::MaximumReuseExamples + 1);
	{
		D::UploadProbe<true> deferred(10, 4096);
		deferred.Deferred();
		deferred.Finish();
	}
	D::Publish(10);
	const auto deferred = D::ToJson(D::Latest())["uploads"][0];
	require(deferred["uploadPageDeferred"] == true && deferred["completedNormally"] == true && deferred["submittedBytes"] == 0);
	{
		D::RebuildProbe<true> ranges(11, 1);
		ranges.Record(D::Reuse::Ranges, 100, 80, 16, 10, 2);
	}
	D::Publish(11);
	const auto ranges = D::ToJson(D::Latest());
	require(ranges["rangeBuckets"] == 1 && ranges["prefixBuckets"] == 0 && ranges["preservedInstances"] == 80 && ranges["dirtyRanges"] == 2);
	require(ranges["reuseExamples"][0]["kind"] == "ranges" && ranges["reuseExamples"][0]["preservedPrefixInstances"] == 10);
	D::SetEnabled(false);
	require(!D::Latest());
	D::SetEnabled(true);
	D::Publish(7);
	require(D::Latest()->generation != first->generation && D::Latest()->uploadCount == 0);
	D::SetEnabled(false);
}
