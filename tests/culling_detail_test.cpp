#include "Diagnostics/CullingDetailJson.h"
#include <stdexcept>
#include <thread>

int main()
{
	namespace D = CSX::ProfilerRecording::CullingDetail;
	const auto require = [](bool condition) { if (!condition) throw std::runtime_error("Culling detail contract failed"); };
	require(!D::Current(1) && !D::Latest());
	D::Publish(1);
	require(!D::Latest());
	D::SetEnabled(true);
	auto* frame = D::Current(1);
	require(frame && frame->nativeCount == 0);
	D::NativeBatch batch{ .stage = D::NativeStage::Readback, .count = 8192, .capacity = 8192, .hidden = 8100, .visible = 92, .valid = true };
	for (std::size_t i = 0; i <= D::MaximumNativeBatches; ++i)
		D::RecordNative(*frame, batch);
	std::thread other([&] { require(!D::Current(1)); });
	other.join();
	D::Publish(1);
	auto first = D::Latest();
	require(first && first->nativeCount == D::MaximumNativeBatches && first->nativeOmitted == 1 && first->otherThreadObservations == 1);
	auto json = D::ToJson(first);
	require(json["native"][0]["atCapacity"] == true && json["native"][0]["hidden"] == 8100);
	require(json["native"][0]["producerFrame"].is_null());
	D::SetEnabled(false);
	require(!D::Current(2) && !D::Latest() && first->frame == 1);
	D::SetEnabled(true);
	frame = D::Current(1);
	require(frame->nativeCount == 0 && frame->generation != first->generation);
	batch.valid = false;
	batch.capacity = 0;
	D::RecordNative(*frame, batch);
	D::Publish(1);
	json = D::ToJson(D::Latest());
	require(json["native"][0]["hidden"].is_null() && json["native"][0]["capacity"].is_null() && json["native"][0]["atCapacity"].is_null());
	D::Publish(2);
	require(D::Latest()->frame == 2 && D::Latest()->nativeCount == 0);
	D::SetEnabled(false);
}
