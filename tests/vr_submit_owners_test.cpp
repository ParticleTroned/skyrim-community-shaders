#include "vr_submit_owner_fixture.h"

namespace
{
	using Key = VRSubmitTemporalSnapshot::Key;
	using Proof = VRSubmitInputFreshnessPolicy::ProducerProof;
	using Identity = VRSubmitInputReusePolicy::CurrentEyeIdentity;

	Key SourceKey(uint32_t frame = 100, uint64_t cycle = 7)
	{
		return { .frame = frame, .generation = 9, .method = uint32_t(Upscaling::UpscaleMethod::kDLSS),
			.inputWidth = 64, .inputHeight = 48, .outputWidth = 128, .outputHeight = 96,
			.compositorCycle = cycle, .depthGeneration = 3 };
	}

	void ResetCameras()
	{
		globals::game::frameBufferCached = {};
		globals::game::nearDistance = 1;
		globals::features::reverseZ.convention = Depth::Convention::Standard;
	}

	void CheckSourceRetentionAndFrozenProducer()
	{
		ResetCameras();
		ID3D11Texture2D depth, motion;
		Upscaling::SubmitTemporalInputs dispatch;
		{
			Upscaling::SubmitSource source;
			const auto key = SourceKey();
			source.BeginCycle(key.compositorCycle);
			Require(source.Cycle() == key.compositorCycle, "Source cycle was not published");
			Require(source.Capture(key, &depth, &motion, { .25f, -.5f }, false, false), "Initial source capture failed");
			Require(depth.references == 2 && motion.references == 2, "Published source did not own both guides");
			uint32_t producer = 0;
			Require(source.Match(key, &depth, &motion, &producer, &dispatch) && producer == 100,
				"Current source did not yield its producer frame and retained inputs");
			Require(depth.references == 3 && motion.references == 3, "Dispatch did not acquire its own source lease");
			globals::game::frameBufferCached.current[0] = Matrix::Identity(90);
			const unsigned depthAcquisitions = depth.acquisitions;
			Require(source.Capture(key, &depth, &motion, { 8, 8 }, true, true), "Repeated producer was rejected");
			Require(depth.acquisitions == depthAcquisitions, "Repeated source capture reacquired its owned guide");
			Upscaling::SubmitTemporalInputs repeated;
			auto afterPresent = key;
			++afterPresent.frame;
			Require(source.Match(afterPresent, &depth, &motion, &producer, &repeated) && producer == 100,
				"Present advancing the frame lost the frozen compositor producer");
			Require(repeated.snapshot.eyes[0].viewProjectionUnjittered.m[3][0] == 1 &&
					repeated.snapshot.scalars.jitterX == .25f && !repeated.snapshot.scalars.historyReset,
				"Repeated source capture replaced frozen cameras, jitter or reset state");
			source.Invalidate();
			Require(!source.Match(key, &depth, &motion, nullptr, nullptr), "Invalidated source remained dispatchable");
			Require(depth.references == 3 && motion.references == 3, "Invalidation released a live dispatch lease");
			Require(!source.Capture(key, &depth, &motion, {}, false, false), "Invalidated producer was recaptured in the same cycle");
		}
		Require(depth.references == 2 && motion.references == 2, "Source destruction lost or leaked a retained dispatch lease");
		dispatch = {};
		Require(depth.references == 1 && motion.references == 1, "Final dispatch lease leaked guide references");
	}

	void CheckSourceRejectionAndSuccessors()
	{
		ResetCameras();
		ID3D11Texture2D depth, motion, replacement;
		Upscaling::SubmitSource source;
		auto key = SourceKey();
		Require(source.Capture(key, &depth, &motion, {}, false, false), "Source setup failed");
		Require(!source.Capture(key, &replacement, &motion, {}, false, false), "Changed same-producer guide was accepted");
		Require(depth.references == 1 && motion.references == 1 && replacement.references == 1,
			"Rejected guide replacement retained or leaked a source");
		Require(!source.Match(key, &depth, &motion, nullptr, nullptr), "Rejected capture left the old producer valid");
		key = SourceKey(101, 8);
		Require(source.Capture(key, &depth, &motion, {}, false, false), "Fresh producer could not recover after rejection");
		Require(source.Capture(SourceKey(99, 6), &replacement, nullptr, {}, false, false),
			"Late producer incorrectly requested reset of the newer source");
		Require(source.Match(key, &depth, &motion, nullptr, nullptr) && replacement.references == 1,
			"Late producer changed the current source or retained its stale resource");
		auto incompatible = key;
		++incompatible.generation;
		Require(!source.Match(incompatible, &depth, &motion, nullptr, nullptr), "Changed generation matched a source lease");
		Require(!source.Capture(incompatible, &depth, &motion, {}, false, false), "Changed same-producer contract was accepted");
		Require(depth.references == 1 && motion.references == 1, "Rejected contract retained invalid source references");
		key = SourceKey(102, 9);
		globals::game::frameBufferCached.current[1].m[0][0] = std::numeric_limits<float>::quiet_NaN();
		Require(!source.Capture(key, &depth, &motion, {}, false, false), "Invalid peer camera published a stereo source");
		Require(depth.references == 1 && motion.references == 1, "Invalid peer camera retained source ownership");
		ResetCameras();
		Require(source.Capture(SourceKey(103, 10), &depth, &motion, {}, false, true), "Pending reset could not seed a new producer");
		Upscaling::SubmitTemporalInputs retained;
		Require(source.Match(SourceKey(103, 10), &depth, &motion, nullptr, &retained) && retained.snapshot.scalars.historyReset,
			"Pending history reset was not frozen with the producer");
		Require(!source.Capture(SourceKey(104, 11), &depth, nullptr, {}, false, false), "Missing guide published a new source");
		Require(depth.references == 2 && motion.references == 2, "Missing guide invalidation lost the previous dispatch lease");
	}

	void CheckRetainedCameraHistory()
	{
		ResetCameras();
		ID3D11Texture2D depth, motion;
		Upscaling::SubmitSource source;
		Require(source.Capture(SourceKey(), &depth, &motion, {}, false, false), "Camera-history source setup failed");
		globals::game::frameBufferCached.previous = {};
		globals::game::frameBufferCached.current = { Matrix::Identity(10), Matrix::Identity(20) };
		Require(source.Capture(SourceKey(101, 8), &depth, &motion, {}, false, false),
			"Adjacent producer could not use retained previous cameras");
		Upscaling::SubmitTemporalInputs dispatch;
		Require(source.Match(SourceKey(101, 8), &depth, &motion, nullptr, &dispatch) &&
				dispatch.snapshot.eyes[0].previousViewProjectionUnjittered.m[3][0] == 1 &&
				dispatch.snapshot.eyes[1].previousViewProjectionUnjittered.m[3][0] == 2,
			"Retained camera history did not use both eyes of the preceding producer");
		auto changed = SourceKey(102, 9);
		++changed.depthGeneration;
		Require(!source.Capture(changed, &depth, &motion, {}, false, false), "Changed depth contract reused old camera history");
		changed.frame = 103;
		changed.compositorCycle = 10;
		Require(source.Capture(changed, &depth, &motion, {}, true, false), "Reset did not seed unavailable camera history");
		Require(source.Match(changed, &depth, &motion, nullptr, &dispatch) &&
				dispatch.snapshot.eyes[0].previousViewProjectionUnjittered.m[3][0] == 10,
			"Reset source did not seed history from the current camera");
	}

	void CheckWorldWitness()
	{
		Upscaling::SubmitSource source;
		globals::state->frameCount = 100;
		const VRVendorRelatchPolicy::WorldResolutionPlanWitness witness{
			.frame = 100, .nativePlan = { 12, 4, 128, 96 }
		};
		source.SetViewport(witness);
		const auto begun = source.BeginWorld();
		Require(begun == witness && !source.Completed(100, witness.nativePlan), "World entry retained previous completion");
		source.CompleteWorld(begun);
		Require(source.Completed(100, witness.nativePlan), "Unchanged completed viewport was not admitted");
		auto changed = witness;
		++changed.nativePlan.generation;
		(void)source.BeginWorld();
		source.SetViewport(changed);
		source.CompleteWorld(begun);
		Require(!source.Completed(100, witness.nativePlan) && !source.Completed(100, changed.nativePlan),
			"Viewport replacement during world rendering proved completion");
		const auto replacement = source.BeginWorld();
		++globals::state->frameCount;
		source.CompleteWorld(replacement);
		Require(!source.Completed(100, changed.nativePlan), "Stale world completion was published after frame turnover");
	}

	struct PairFixture
	{
		ID3D11Texture2D color, rightColor, depth, motion;
		std::array<Upscaling::SubmitStageCurrentEyeSourceOwners, 2> owners;
		Upscaling::PairedSubmit pair;
		VRSubmitColorContract::Contract colorContract{ VRSubmitColorContract::Transfer::Gamma };
		VRSubmitInputFreshnessPolicy::ProducerAdmission producer{
			.compositorCycle = 7, .matchedOuterBoundaryToken = 19, .submitFrame = 100,
			.lastWorldRenderFrame = 100, .lastCompletedWorldRenderFrame = 100,
			.method = uint32_t(Upscaling::UpscaleMethod::kDLSS), .generation = 9, .producedEyeMask = 3,
			.sourceWidth = 128, .sourceHeight = 48, .sourceMipLevels = 1, .sourceArraySize = 1,
			.sourceFormat = 28, .sourceSampleCount = 1, .colorSpace = 1,
			.sourceContainsBothEyes = true, .sourceSignatureProven = true
		};
		NeuralRendering::TemporalAdmissionResult admission{
			.admitted = true, .retainedWorldFrame = true, .sourceWorldFrame = 100
		};
		VRSubmitSourceRegion region{ .box = { 64, 0, 0, 128, 48, 1 }, .subresource = 2,
			.width = 64, .height = 48, .depthOffsetX = 64, .depthWidth = 64, .depthHeight = 48,
			.valid = true, .matchesExpectedSize = true };

		PairFixture()
		{
			producer.colorSource = reinterpret_cast<uintptr_t>(&color);
			producer.depthSource = reinterpret_cast<uintptr_t>(&depth);
			producer.motionVectorSource = reinterpret_cast<uintptr_t>(&motion);
			producer.eyes[0] = { .right = 64, .bottom = 48, .depthWidth = 64, .depthHeight = 48 };
			producer.eyes[1] = { .left = 64, .right = 128, .bottom = 48, .depthWidth = 64, .depthHeight = 48, .depthOffsetX = 64 };
			for (auto& owner : owners) {
				owner.color.copy_from(&color);
				owner.depth.copy_from(&depth);
				owner.motionVectors.copy_from(&motion);
			}
		}
		Proof ProofForPair() const { return VRSubmitInputFreshnessPolicy::ResolveProducerProof(producer); }
		Identity Current(uint32_t eye) const
		{
			return VRSubmitInputReusePolicy::ResolveCurrentEyeIdentity(producer, { .scopeToken = 19 }, eye, producer.eyes[eye]);
		}
		bool Begin(const Proof& proof, bool peer = true, const Identity& identity = {})
		{
			return pair.Begin(producer.submitFrame, producer.compositorCycle, producer.generation,
				reinterpret_cast<ID3D11Texture2D*>(producer.colorSource), colorContract, proof, peer, identity, owners);
		}
		void Publish(uint32_t eye, const Proof& proof, const Identity* identity = nullptr)
		{
			pair.Publish(eye, { region, proof, admission, colorContract, producer.submitFrame, producer.compositorCycle,
				producer.generation, Upscaling::UpscaleMethod::kDLSS, 31, 64, 48, 128, 96, true, identity, 1.5f },
				{ .usedDLSSSharpening = true, .usedMenuFinalComposite = true, .menuLayerGeneration = 13 });
		}
	};

	void CheckPairPublicationReplayAndReset()
	{
		PairFixture fixture;
		const auto proof = fixture.ProofForPair();
		Require(proof.IsValid() && fixture.Begin(proof), "Pair did not begin with a fresh producer");
		fixture.Publish(0, proof);
		fixture.Publish(1, proof);
		const auto& right = fixture.pair.Eye(1);
		Require(right.ready && right.frame == 100 && right.compositorCycle == 7 && right.generation == 9 &&
				right.neuralSettingsKey == 31 && right.sourceWorldFrame == 100 && right.retainedWorldFrame &&
				right.temporalAdmissionAdmitted && right.sourceSubresource == 2 && right.sourceBoxLeft == 64 &&
				right.sourceBoxRight == 128 && right.sourceBoxBottom == 48 && right.depthOffsetX == 64 &&
				right.depthWidth == 64 && right.depthHeight == 48 && right.outputWidth == 128 && right.outputHeight == 96 &&
				VRSubmitInputFreshnessPolicy::MatchesProducerProof(right.inputProof, proof),
			"Pair publication lost source, temporal, resource or region provenance");
		const unsigned acquisitions = fixture.color.acquisitions;
		++fixture.producer.submitFrame;
		Require(!fixture.Begin(proof) && fixture.pair.Eye(0).ready && fixture.color.acquisitions == acquisitions,
			"Same compositor producer after Present lost cached eyes or reacquired ownership");
		const auto original = right;
		fixture.pair.ReplayFullEye(1, original, { .usedDLSSSharpening = false });
		Require(fixture.pair.Eye(1).ready && !fixture.pair.Eye(1).usedFoveatedVendorPath &&
				fixture.pair.Eye(1).foveatedBlendFalloff == FoveatedBlendPolicy::NeutralFalloff &&
				!fixture.pair.Eye(1).presentation.usedDLSSSharpening && fixture.pair.Eye(1).neuralSettingsKey == 31 &&
				VRSubmitInputFreshnessPolicy::MatchesProducerProof(fixture.pair.Eye(1).inputProof, proof),
			"Full-eye replay retained foveation state or lost producer provenance");
		fixture.pair.DiscardEye(1);
		Require(fixture.pair.Eye(0).ready && !fixture.pair.Eye(1).ready, "Discarding one eye discarded its peer");
		fixture.pair.DiscardEyes();
		Require(!fixture.pair.Eye(0).ready && fixture.color.references == 4, "Eye invalidation prematurely released the source lease");
		fixture.pair.Reset();
		fixture.pair.Reset();
		Require(fixture.color.references == 3 && !fixture.pair.Eye(0).ready && !fixture.pair.Eye(1).ready,
			"Pair reset leaked ownership or retained a cached eye");
		Require(fixture.Begin(proof), "Reset prevented a fresh source lease");
	}

	void CheckChangedPairProducer()
	{
		const auto reject = [](auto change, const char* message) {
			PairFixture fixture;
			auto proof = fixture.ProofForPair();
			Require(fixture.Begin(proof), "Changed producer setup failed");
			fixture.Publish(0, proof);
			fixture.Publish(1, proof);
			change(fixture, proof);
			Require(fixture.Begin(proof) && !fixture.pair.Eye(0).ready && !fixture.pair.Eye(1).ready, message);
		};
		reject([](auto& fixture, auto&) { ++fixture.producer.compositorCycle; }, "New compositor cycle retained old paired eyes");
		reject([](auto&, auto& proof) { ++proof.pairProducerToken; }, "New producer token retained old paired eyes");
		reject([](auto&, auto& proof) { ++proof.sourceWorldFrame; }, "New world producer retained old paired eyes");
		reject([](auto& fixture, auto&) { ++fixture.producer.generation; }, "New generation retained old paired eyes");
		reject([](auto& fixture, auto&) { fixture.colorContract.transfer = VRSubmitColorContract::Transfer::Linear; },
			"Changed color contract retained old paired eyes");
		reject([](auto& fixture, auto&) { fixture.producer.colorSource = reinterpret_cast<uintptr_t>(&fixture.rightColor); },
			"Replaced source texture retained old paired eyes");
	}

	void CheckCurrentEyeRetention()
	{
		const auto prepare = [](PairFixture& fixture) {
			const auto left = fixture.Current(0);
			Require(left.IsValid() && fixture.Begin({}, false, left), "Current-eye source setup failed");
			fixture.Publish(0, {}, &left);
			fixture.producer.colorSource = reinterpret_cast<uintptr_t>(&fixture.rightColor);
			fixture.owners[1].color.copy_from(&fixture.rightColor);
		};
		PairFixture fixture;
		prepare(fixture);
		const auto right = fixture.Current(1);
		Require(fixture.Begin({}, false, right) && fixture.pair.Eye(0).ready && !fixture.pair.Eye(1).ready,
			"Same-scope right-eye source discarded the independently retained left eye");
		Require(!fixture.pair.Eye(0).inputProof.IsValid() &&
				!VRSubmitInputFreshnessPolicy::CanConsumePeerInputs(fixture.pair.Eye(0).inputProof, 0),
			"Independent eye retention invented paired-input freshness");
		fixture.Publish(1, {}, &right);
		auto differentScope = right;
		++differentScope.scopeToken;
		Require(!VRSubmitInputReusePolicy::MatchesCurrentEyeIdentity(fixture.pair.Eye(1).currentEyeIdentity, differentScope),
			"Cached current-eye output survived a different outer producer scope");
		const auto reject = [&](auto change, const char* message) {
			PairFixture candidate;
			prepare(candidate);
			auto identity = candidate.Current(1);
			change(candidate, identity);
			Require(candidate.Begin({}, false, identity) && !candidate.pair.Eye(0).ready, message);
		};
		reject([](auto& candidate, auto&) { candidate.owners[0].depth = nullptr; }, "Missing depth owner retained a current-eye result");
		reject([](auto& candidate, auto&) { candidate.owners[0].motionVectors = nullptr; }, "Missing motion owner retained a current-eye result");
		reject([](auto& candidate, auto&) { candidate.owners[0].color.copy_from(&candidate.rightColor); },
			"Replaced color owner retained a current-eye result");
		reject([](auto&, auto& identity) { ++identity.scopeToken; }, "New outer scope retained the old current-eye result");
		reject([](auto&, auto& identity) { ++identity.source.generation; }, "New source generation retained the old current-eye result");
	}
}

int main()
{
	try {
		CheckSourceRetentionAndFrozenProducer();
		CheckSourceRejectionAndSuccessors();
		CheckRetainedCameraHistory();
		CheckWorldWitness();
		CheckPairPublicationReplayAndReset();
		CheckChangedPairProducer();
		CheckCurrentEyeRetention();
		std::puts("Production submit owners: source leases, frozen producers, paired replay and invalidation passed");
	} catch (const std::exception& error) {
		std::fprintf(stderr, "%s\n", error.what());
		return 1;
	}
}
